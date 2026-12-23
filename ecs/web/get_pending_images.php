<?php
/* Worker 领取接口：使用短事务和租约令牌保证一张图片同一时刻只被一个 Worker 处理。 */
header('Content-Type: application/json; charset=utf-8');

require_once __DIR__ . '/control_store.php';

$db_file = __DIR__ . '/database/audio_camera.db';
$limit = max(1, min((int)($_GET['limit'] ?? 1), 100));
$client_id = isset($_GET['client_id']) ? trim((string)$_GET['client_id']) : '';
$lease_ttl = max(60, min((int)(getenv('FIRECODE_LEASE_TTL') ?: 600), 3600));
$ttl_modifier = '-' . $lease_ttl . ' seconds';
$transaction_started = false;

try {
    $conn = control_db();
    $conn->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
    $conn->exec('PRAGMA busy_timeout = 5000');
    $conn->exec('BEGIN IMMEDIATE');
    $transaction_started = true;
    if (!control_state($conn)['enabled']) {
        control_heartbeat($conn,'paused');$conn->exec('COMMIT');$transaction_started=false;
        echo json_encode(['code'=>'OK','data'=>[],'count'=>0,'detection_enabled'=>false]);exit;
    }
    control_heartbeat($conn,'running');

    // 已超时的租约可重新领取，避免 Worker 意外退出导致任务永久卡住。
    $where = "(status = 0 OR (status = 1 AND leased_at < datetime('now', :ttl)))";
    if ($client_id !== '') {
        $where .= ' AND client_id = :client_id';
    }
    $stmt = $conn->prepare(
        "SELECT id, client_id, upload_time, image_path, device_model
         FROM device_data WHERE $where ORDER BY created_at ASC LIMIT :limit"
    );
    $stmt->bindValue(':ttl', $ttl_modifier, PDO::PARAM_STR);
    if ($client_id !== '') {
        $stmt->bindValue(':client_id', $client_id, PDO::PARAM_STR);
    }
    $stmt->bindValue(':limit', $limit, PDO::PARAM_INT);
    $stmt->execute();
    $candidates = $stmt->fetchAll(PDO::FETCH_ASSOC);

    $claim = $conn->prepare(
        "UPDATE device_data SET status = 1, lease_token = :token, leased_at = CURRENT_TIMESTAMP
         WHERE id = :id AND (status = 0 OR (status = 1 AND leased_at < datetime('now', :ttl)))"
    );
    $images = [];
    foreach ($candidates as $image) {
        $token = bin2hex(random_bytes(32));
        $claim->execute([':token' => $token, ':id' => $image['id'], ':ttl' => $ttl_modifier]);
        if ($claim->rowCount() !== 1) {
            continue;
        }
        $image['lease_token'] = $token;
        $image['leased_at'] = gmdate('Y-m-d H:i:s');
        $images[] = $image;
    }
    $conn->exec('COMMIT');
    $transaction_started = false;

    // 允许显式配置公网图片基址，未配置时根据当前请求生成。
    $configured_base = trim((string)(getenv('FIRECODE_PUBLIC_BASE_URL') ?: ''));
    if ($configured_base === '') {
        $scheme = (!empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off') ? 'https' : 'http';
        $host = preg_replace('/[^A-Za-z0-9.\-:\[\]]/', '', (string)($_SERVER['HTTP_HOST'] ?? '127.0.0.1'));
        $configured_base = $scheme . '://' . ($host ?: '127.0.0.1');
    }
    foreach ($images as &$image) {
        $image['image_url'] = rtrim($configured_base, '/') . '/' . ltrim($image['image_path'], '/');
    }
    unset($image);

    echo json_encode([
        'code' => 'OK',
        'message' => empty($images) ? '没有待检测的图片' : '领取成功',
        'data' => $images,
        'count' => count($images),
        'lease_ttl_seconds' => $lease_ttl,
        'detection_enabled' => true,
    ], JSON_UNESCAPED_UNICODE | JSON_UNESCAPED_SLASHES);
} catch (Throwable $e) {
    if ($transaction_started && isset($conn)) {
        $conn->exec('ROLLBACK');
    }
    error_log('领取图片失败: ' . $e->getMessage());
    http_response_code(500);
    echo json_encode(['code' => 'ERROR', 'message' => '领取图片失败', 'data' => [], 'count' => 0], JSON_UNESCAPED_UNICODE);
}
?>
