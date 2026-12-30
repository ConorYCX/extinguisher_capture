<?php
/* Shared SQLite control state. Never executes shell commands. */
function control_db(): PDO {
    $directory = __DIR__ . '/database';
    if (!is_dir($directory) && !mkdir($directory, 0755, true) && !is_dir($directory)) throw new RuntimeException('数据库目录创建失败');
    $db = new PDO('sqlite:' . $directory . '/audio_camera.db');
    $db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
    $db->exec('PRAGMA busy_timeout=5000');
    $db->exec('CREATE TABLE IF NOT EXISTS detection_control (id INTEGER PRIMARY KEY CHECK(id=1), enabled INTEGER NOT NULL DEFAULT 1, updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP, heartbeat_at TEXT, worker_state TEXT)');
    $db->exec('INSERT OR IGNORE INTO detection_control(id,enabled) VALUES(1,1)');
    $db->exec("CREATE TABLE IF NOT EXISTS device_config_commands (
        command_id TEXT PRIMARY KEY, old_client_id TEXT NOT NULL, new_client_id TEXT NOT NULL,
        server_url TEXT NOT NULL, status TEXT NOT NULL DEFAULT 'pending',
        created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP, offered_at TEXT, acknowledged_at TEXT)");
    $db->exec("CREATE UNIQUE INDEX IF NOT EXISTS uq_device_config_active ON device_config_commands(old_client_id) WHERE status IN ('pending','offered')");
    return $db;
}
function control_state(PDO $db): array {
    $row = $db->query('SELECT * FROM detection_control WHERE id=1')->fetch(PDO::FETCH_ASSOC);
    $row['enabled'] = (bool)$row['enabled'];
    $row['worker_online'] = !empty($row['heartbeat_at']) && (time() - strtotime($row['heartbeat_at'] . ' UTC') < 90);
    return $row;
}
function control_heartbeat(PDO $db, string $state): void {
    $q=$db->prepare('UPDATE detection_control SET heartbeat_at=CURRENT_TIMESTAMP,worker_state=? WHERE id=1');$q->execute([$state]);
}
function valid_device_id(string $id): bool { return preg_match('/^[A-Za-z0-9_-]{1,64}$/D', $id) === 1; }
function normalized_device_url(string $value): string {
    $value=trim($value);
    if (strpos($value, '://') === false) $value='http://' . $value;
    $parts=parse_url($value);
    // Native 4G transport currently supports HTTP at port 80 only. Keep both transports consistent.
    if (!$parts || strtolower($parts['scheme'] ?? '') !== 'http' || empty($parts['host']) || isset($parts['user']) || isset($parts['pass']) || isset($parts['query']) || isset($parts['fragment']) || (isset($parts['port']) && $parts['port'] !== 80)) throw new InvalidArgumentException('服务器地址须为HTTP地址（80端口），不含账号、查询或片段');
    $host=$parts['host'];
    if (!preg_match('/^[A-Za-z0-9.-]{1,95}$/D', $host)) throw new InvalidArgumentException('服务器域名或IPv4地址无效');
    $path=$parts['path'] ?? '';
    if ($path === '' || $path === '/') $path='/audio_camera2.php';
    elseif (str_ends_with($path, '/')) $path.='audio_camera2.php';
    elseif (!str_ends_with($path, '.php')) $path.='/audio_camera2.php';
    if (!preg_match('~^/[A-Za-z0-9_./-]+\.php$~D', $path) || str_contains($path, '..')) throw new InvalidArgumentException('上传接口路径无效');
    $url='http://' . $host . $path;
    if (strlen($url)>180) throw new InvalidArgumentException('服务器地址不能超过180字节');
    return $url;
}
function device_commands(PDO $db): array {
    return $db->query("SELECT command_id,old_client_id,new_client_id,server_url,status,created_at,offered_at FROM device_config_commands WHERE status IN ('pending','offered') ORDER BY created_at,command_id")->fetchAll(PDO::FETCH_ASSOC);
}
function save_device_command(PDO $db,string $old,string $new,string $url): array {
    if (!valid_device_id($old) || !valid_device_id($new)) throw new InvalidArgumentException('client_id须为1至64位字母、数字、下划线或连字符');
    $url=normalized_device_url($url);
    $db->exec('BEGIN IMMEDIATE');
    try {
        $q=$db->prepare("SELECT * FROM device_config_commands WHERE old_client_id=? AND status IN ('pending','offered')");$q->execute([$old]);$existing=$q->fetch(PDO::FETCH_ASSOC);
        if ($existing && $existing['status']==='offered') throw new DomainException('指令已发送，等待设备确认，暂不能覆盖');
        if ($existing && $existing['new_client_id']===$new && $existing['server_url']===$url) { $db->exec('COMMIT');return $existing; }
        if ($existing) { $q=$db->prepare("UPDATE device_config_commands SET status='cancelled' WHERE command_id=? AND status='pending'");$q->execute([$existing['command_id']]); }
        $id=bin2hex(random_bytes(32));$q=$db->prepare('INSERT INTO device_config_commands(command_id,old_client_id,new_client_id,server_url) VALUES(?,?,?,?)');$q->execute([$id,$old,$new,$url]);
        $db->exec('COMMIT');return ['command_id'=>$id,'old_client_id'=>$old,'new_client_id'=>$new,'server_url'=>$url,'status'=>'pending'];
    } catch(Throwable $error) { if ($db->inTransaction()) $db->exec('ROLLBACK');throw $error; }
}
function cancel_device_command(PDO $db,string $id): string {
    if (!preg_match('/^[a-f0-9]{64}$/D', $id)) throw new InvalidArgumentException('指令编号无效');
    $db->exec('BEGIN IMMEDIATE');
    try {
        $q=$db->prepare('SELECT status FROM device_config_commands WHERE command_id=?');$q->execute([$id]);$state=$q->fetchColumn();
        if ($state===false) throw new DomainException('找不到这条指令，列表可能已刷新');
        if ($state==='acknowledged') throw new DomainException('设备已确认执行，服务器无法撤回');
        if (!in_array($state,['pending','offered','cancelled'],true)) throw new DomainException('该指令状态不支持删除');
        if ($state!=='cancelled') {
            /* BEGIN IMMEDIATE serializes cancellation against command offer and receipt.
               Once this commit succeeds, future upload requests cannot select the command. */
            $q=$db->prepare("UPDATE device_config_commands SET status='cancelled' WHERE command_id=? AND status IN ('pending','offered')");
            $q->execute([$id]);
            if ($q->rowCount() !== 1) throw new RuntimeException('指令状态已变化，请刷新后重试');
        }
        $db->exec('COMMIT');
        return $state;
    } catch(Throwable $error) { if($db->inTransaction())$db->exec('ROLLBACK');throw $error; }
}
function offer_device_command(PDO $db,string $client): ?array {
    $db->exec('BEGIN IMMEDIATE');
    try {
        $q=$db->prepare("SELECT * FROM device_config_commands WHERE old_client_id=? AND status IN ('pending','offered') ORDER BY created_at LIMIT 1");$q->execute([$client]);$row=$q->fetch(PDO::FETCH_ASSOC);
        if (!$row) {$db->exec('COMMIT');return null;}
        $q=$db->prepare("UPDATE device_config_commands SET status='offered',offered_at=COALESCE(offered_at,CURRENT_TIMESTAMP) WHERE command_id=?");$q->execute([$row['command_id']]);$db->exec('COMMIT');
        return ['command_id'=>$row['command_id'],'old_client_id'=>$row['old_client_id'],'new_client_id'=>$row['new_client_id'],'server_url'=>$row['server_url']];
    } catch(Throwable $error) {if($db->inTransaction())$db->exec('ROLLBACK');throw $error;}
}
function acknowledge_device_command(PDO $db,string $id,string $client,string $url): bool {
    if (!preg_match('/^[a-f0-9]{64}$/D',$id)) return false;
    $db->exec('BEGIN IMMEDIATE');
    try {
        $q=$db->prepare('SELECT * FROM device_config_commands WHERE command_id=?');$q->execute([$id]);$row=$q->fetch(PDO::FETCH_ASSOC);
        if (!$row || !in_array($row['status'],['offered','acknowledged'],true) || $row['new_client_id']!==$client || $row['server_url']!==$url) {$db->exec('ROLLBACK');return false;}
        $q=$db->prepare("UPDATE device_config_commands SET status='acknowledged',acknowledged_at=COALESCE(acknowledged_at,CURRENT_TIMESTAMP) WHERE command_id=?");$q->execute([$id]);$db->exec('COMMIT');return true;
    } catch(Throwable $error) {if($db->inTransaction())$db->exec('ROLLBACK');throw $error;}
}

// 可选的设备回包认证。旧固件不带挑战值，保留原 JSON。
// MAC 覆盖实际发送的 JSON 字节，设备无需重新序列化字段。
function check_reply_auth(): void {
    $nonce = $_POST['reply_nonce'] ?? null;
    if ($nonce === null) return;
    $key = getenv('FIRECODE_REPLY_KEY');
    if (!is_string($nonce) || !preg_match('/^[0-9a-f]{32}$/D', $nonce) ||
        !is_string($key) || !preg_match('/^[0-9a-f]{64}$/D', $key)) {
        http_response_code(503);
        echo '{"code":"ERROR","message":"reply authentication unavailable"}';
        exit;
    }
}
function device_response(string $operation, array $data, int $status=200): void {
    http_response_code($status);
    $payload = json_encode($data, JSON_UNESCAPED_UNICODE | JSON_UNESCAPED_SLASHES | JSON_THROW_ON_ERROR);
    $nonce = $_POST['reply_nonce'] ?? null;
    if ($nonce === null) { echo $payload; return; }
    $key = getenv('FIRECODE_REPLY_KEY');
    $tag = hash_hmac('sha256', "$operation\n$nonce\n$status\n".$payload, $key);
    echo '{"mac":"'.$tag.'","payload":'.$payload.'}';
}
