<?php

/* 设备上传入口：保存图片，并将记录以 status=0 放入异步识别队列。 */

header('Content-Type: application/json; charset=utf-8');
require_once __DIR__ . '/control_store.php';
check_reply_auth();

$db_file = __DIR__ . '/database/audio_camera.db';
$base_dir = __DIR__;

// 获取POST数据
$client_id = is_string($_POST['client_id'] ?? null) ? trim($_POST['client_id']) : '';//获取设备上传的client_id
$time = is_string($_POST['time'] ?? null) ? trim($_POST['time']) : '';//获取设备上传的时间

// 与固件的模组读取规则一致。标识按本次上传保存，保留前导零和 ICCID 的十六进制字母。
// 旧设备不带这些字段，读卡失败或字段无效也不应阻断图片上传。
function optional_identifier(string $field, string $pattern): ?string
{
    $value = $_POST[$field] ?? null;
    if (!is_string($value)) return null;
    $value = trim($value);
    return preg_match($pattern, $value) === 1 ? $value : null;
}
// 同一份脚本可在站点以不同文件名部署，入口由服务器确定。
$endpoint = basename($_SERVER['SCRIPT_FILENAME'] ?? __FILE__);
$firmware = optional_identifier('firmware_version', '/^[A-Za-z0-9][A-Za-z0-9._+-]{0,31}$/D');
$imei = optional_identifier('imei', '/^[0-9]{15}$/D');
$iccid = optional_identifier('iccid', '/^[0-9A-Fa-f]{18,22}$/D');

//校验设备ID和上传文件，避免非法路径和无效上传进入存储目录
if (!preg_match('/^[A-Za-z0-9_-]{1,64}$/', $client_id) || $time === '' || strlen($time) > 64 ||
    !isset($_FILES['files']) || $_FILES['files']['error'] !== UPLOAD_ERR_OK ||
    !is_uploaded_file($_FILES['files']['tmp_name'])) {
    http_response_code(400);
    echo json_encode(['code' => 'ERROR', 'message' => '上传参数或图片文件无效']);
    exit;
}

//确保数据库目录存在，首次部署时无需手动创建
$db_dir = dirname($db_file);
if (!is_dir($db_dir) && !mkdir($db_dir, 0755, true) && !is_dir($db_dir)) {
    http_response_code(500);
    echo json_encode(['code' => 'ERROR', 'message' => '数据库目录创建失败']);
    exit;
}

$path = $base_dir . '/audio_camera/' . $client_id;
if (!is_dir($path) && !@mkdir($path, 0755, true) && !is_dir($path)) {
    http_response_code(500);
    echo json_encode(['code'=>'ERROR','message'=>'设备目录创建失败']);
    exit;
}
$time_safe = preg_replace('/[^A-Za-z0-9_-]/', '_', $time);
$tmp = $_FILES['files']['tmp_name'];
$saved = null;
$transaction_started = false;
try {
    $conn = new PDO("sqlite:" . $db_file); 
    $conn->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION); 
    $conn->exec("PRAGMA busy_timeout=5000;");
    
    // 更新 PHP 后、完整迁移前也能接收上传。先获得写锁，避免并发首传重复补列。
    $conn->exec('BEGIN IMMEDIATE');
    $transaction_started = true;
    $conn->exec("CREATE TABLE IF NOT EXISTS device_data ( 
        id INTEGER PRIMARY KEY AUTOINCREMENT, 
        client_id TEXT NOT NULL, 
        imei TEXT,
        iccid TEXT,
        upload_endpoint TEXT,
        firmware_version TEXT,
        upload_time TEXT NOT NULL, 
        image_path TEXT,  
        status INTEGER DEFAULT 0,
        lease_token TEXT,
        leased_at TEXT,
        review_reason TEXT,
        device_model TEXT,
        classification TEXT,
        confidence REAL,
        readability REAL,
        needle_angle REAL,
        green_interval TEXT,
        model_version TEXT,
        reason TEXT,
        result_hash TEXT,
        created_at DATETIME DEFAULT CURRENT_TIMESTAMP 
    )");

    $columns = $conn->query('PRAGMA table_info(device_data)')->fetchAll(PDO::FETCH_COLUMN, 1);
    foreach (array_diff(['imei', 'iccid', 'upload_endpoint', 'firmware_version'], array_map('strtolower', $columns)) as $column) {
        $conn->exec("ALTER TABLE device_data ADD COLUMN $column TEXT");
    }
    // 回包丢失会触发同一 JPEG 重传。独立保存去重键，队列记录归档后仍然生效。
    $conn->exec("CREATE TABLE IF NOT EXISTS upload_receipts (
        request_key TEXT PRIMARY KEY, image_path TEXT NOT NULL
    ) WITHOUT ROWID");
    $digest = hash_file('sha256', $tmp);
    if ($digest === false) throw new RuntimeException('Cannot read upload');
    $key = hash('sha256', serialize([$client_id, $time, $digest]));
    $stmt = $conn->prepare("SELECT image_path FROM upload_receipts WHERE request_key=?");
    $stmt->execute([$key]);
    $existing = $stmt->fetchColumn();
    $stmt->closeCursor();
    if ($existing === false || !is_file($base_dir.'/'.$existing)) {
        $stem = 'audio_camera/'.$client_id.'/'.$time_safe;
        $relative_path = $stem.'.jpg';
        // 同秒不同图片保留独立文件，禁止覆盖已经排队或归档的原图。
        if (file_exists($base_dir.'/'.$relative_path)) {
            $relative_path = $stem.'_'.bin2hex(random_bytes(12)).'.jpg';
        }
        $destination = $base_dir.'/'.$relative_path;
        if (!move_uploaded_file($tmp, $destination)) throw new RuntimeException('Cannot save upload');
        $saved = $destination;
        $stmt = $conn->prepare("INSERT INTO device_data (client_id, imei, iccid, upload_endpoint, firmware_version, upload_time, image_path, status)
                               VALUES (?, ?, ?, ?, ?, ?, ?, 0)");
        $stmt->execute([$client_id, $imei, $iccid, $endpoint, $firmware, $time, $relative_path]);
        $conn->prepare("INSERT OR REPLACE INTO upload_receipts VALUES (?, ?)")->execute([$key, $relative_path]);
    }
    $conn->exec('COMMIT');
    $transaction_started = false;
} catch(Throwable $e) {
    // 仍持有写锁时只清理本次新文件。
    if ($saved !== null && is_file($saved)) unlink($saved);
    if ($transaction_started) {
        $conn->exec('ROLLBACK');
    }
    // 数据库错误记录到日志
    error_log("数据库错误: " . $e->getMessage());
    http_response_code(500);
    echo json_encode(['code' => 'ERROR', 'message' => '数据库写入失败']);
    exit;
}

// 新旧固件都用回包的 imei 核对本次 client_id，不能替换为请求中的硬件 IMEI。
$ret = array('code'=>'OK','imei'=>$client_id,'time'=>$time,'sleep_time_ok'=>60,'sleep_time_err'=>60);
    
try {
    // Older firmware still uploads; only capable firmware is offered a command.
    if ((string)($_POST['config_protocol'] ?? '') === '1') {
        $command=offer_device_command(control_db(),$client_id);
        if ($command !== null) $ret['device_config']=$command;
    }
} catch(Throwable $error) { error_log('配置下发失败，保留等待重试: '.$error->getMessage()); }
device_response("upload", $ret);
