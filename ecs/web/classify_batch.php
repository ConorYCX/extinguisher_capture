<?php
/* Worker 回写接口：验证租约和结果字段，再原子移动或更新识别记录。 */
header('Content-Type: application/json; charset=utf-8');
require_once __DIR__ . '/recognition_details.php';

$database_dir = __DIR__ . '/database';
$main_path = $database_dir . '/audio_camera.db';
$normal_path = $database_dir . '/audio_camera_normal.db';
$abnormal_path = $database_dir . '/audio_camera_abnormal.db';

function fail_request(int $status, string $message): void
{
    http_response_code($status);
    echo json_encode(['code' => 'ERROR', 'message' => $message], JSON_UNESCAPED_UNICODE);
    exit;
}

function finite_unit($value, string $name): float
{
    if (!is_int($value) && !is_float($value)) {
        throw new InvalidArgumentException($name . ' 必须是数值');
    }
    $number = (float)$value;
    if (!is_finite($number) || $number < 0.0 || $number > 1.0) {
        throw new InvalidArgumentException($name . ' 必须在 0 到 1 之间');
    }
    return $number;
}

function optional_angle($value): ?float
{
    if ($value === null) {
        return null;
    }
    if (!is_int($value) && !is_float($value)) {
        throw new InvalidArgumentException('needle_angle 必须为数值或 null');
    }
    $angle = (float)$value;
    if (!is_finite($angle)) {
        throw new InvalidArgumentException('needle_angle 不是有限数值');
    }
    return fmod(fmod($angle, 360.0) + 360.0, 360.0);
}

function optional_interval($value): ?string
{
    if ($value === null) {
        return null;
    }
    if (!is_array($value) || count($value) !== 2) {
        throw new InvalidArgumentException('green_interval 必须为两个角度或 null');
    }
    $angles = [];
    foreach ($value as $angle) {
        if (!is_int($angle) && !is_float($angle)) {
            throw new InvalidArgumentException('green_interval 角度必须是数值');
        }
        $number = (float)$angle;
        if (!is_finite($number)) {
            throw new InvalidArgumentException('green_interval 包含非有限数值');
        }
        $angles[] = fmod(fmod($number, 360.0) + 360.0, 360.0);
    }
    return json_encode($angles, JSON_UNESCAPED_SLASHES);
}

function bounded_string($value, string $name, int $maximum): string
{
    if (!is_string($value) || trim($value) === '' || strlen($value) > $maximum) {
        throw new InvalidArgumentException($name . ' 无效');
    }
    return trim($value);
}

function normalize_item(array $item): array
{
    // 将不可信 JSON 归一化为固定字段，并生成幂等写入所需的结果哈希。
    $image_id = filter_var($item['image_id'] ?? null, FILTER_VALIDATE_INT);
    if ($image_id === false || $image_id <= 0) {
        throw new InvalidArgumentException('image_id 必须为正整数');
    }
    $classification = $item['classification'] ?? null;
    if (!in_array($classification, ['normal', 'abnormal', 'review'], true)) {
        throw new InvalidArgumentException('classification 必须为 normal、abnormal 或 review');
    }
    $token = bounded_string($item['lease_token'] ?? null, 'lease_token', 128);
    if (!preg_match('/^[a-f0-9]{64}$/', $token)) {
        throw new InvalidArgumentException('lease_token 格式无效');
    }
    $normalized = [
        'image_id' => (int)$image_id,
        'lease_token' => $token,
        'classification' => $classification,
        'confidence' => finite_unit($item['confidence'] ?? null, 'confidence'),
        'readability' => finite_unit($item['readability'] ?? null, 'readability'),
        'needle_angle' => optional_angle($item['needle_angle'] ?? null),
        'green_interval' => optional_interval($item['green_interval'] ?? null),
        'model_version' => bounded_string($item['model_version'] ?? null, 'model_version', 100),
        'reason' => bounded_string($item['reason'] ?? null, 'reason', 200),
    ];
    $normalized = array_merge($normalized, normalize_result_details($item));
    $normalized['result_hash'] = hash('sha256', json_encode([
        $normalized['image_id'], $normalized['lease_token'], $normalized['classification'],
        $normalized['confidence'], $normalized['readability'], $normalized['needle_angle'],
        $normalized['green_interval'], $normalized['model_version'], $normalized['reason'],
        $normalized['reason_text'], $normalized['reasons_json'],
        $normalized['measurement_details_json'], $normalized['dial_background_json'],
        $normalized['annotation_sha256'],
    ], JSON_UNESCAPED_SLASHES | JSON_PRESERVE_ZERO_FRACTION));
    return $normalized;
}

function existing_result(PDO $connection, string $token): ?array
{
    // 人工结论可能已将记录移到另一库。重试只校验 Worker 原判及其哈希，不用所在库推断原判。
    foreach (['normaldb', 'abnormaldb'] as $schema) {
        $statement = $connection->prepare("SELECT machine_classification, result_hash FROM $schema.classified_images WHERE lease_token = :token");
        $statement->execute([':token' => $token]);
        $row = $statement->fetch(PDO::FETCH_ASSOC);
        if ($row) {
            return $row;
        }
    }
    return null;
}

// Bound total JSON as well as each image. The worker uses small batches.
$raw_input = file_get_contents('php://input', false, null, 0, 16777217);
if ($raw_input === false || strlen($raw_input) > 16777216) {
    fail_request(413, '结果请求超过 16 MiB 限制');
}
$input = json_decode($raw_input, true, 48);
if (!is_array($input) || !isset($input['classifications']) || !is_array($input['classifications']) || empty($input['classifications'])) {
    fail_request(400, 'classifications 必须是非空数组');
}
if (count($input['classifications']) > 100) {
    fail_request(400, '单次最多提交 100 条结果');
}

$items = [];
try {
    foreach ($input['classifications'] as $item) {
        if (!is_array($item)) {
            throw new InvalidArgumentException('每个分类项必须是对象');
        }
        $items[] = normalize_item($item);
    }
} catch (InvalidArgumentException | JsonException $error) {
    fail_request(400, $error->getMessage());
}

try {
    if (!is_dir($database_dir)) {
        throw new RuntimeException('数据库目录不存在');
    }
    $connection = new PDO('sqlite:' . $main_path);
    $connection->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
    $connection->exec('PRAGMA busy_timeout = 5000');
    $connection->exec('PRAGMA journal_mode = DELETE');
    $connection->exec("ATTACH DATABASE " . $connection->quote($normal_path) . " AS normaldb");
    $connection->exec("ATTACH DATABASE " . $connection->quote($abnormal_path) . " AS abnormaldb");
    $connection->exec('PRAGMA normaldb.journal_mode = DELETE');
    $connection->exec('PRAGMA abnormaldb.journal_mode = DELETE');

    $select = $connection->prepare(
        'SELECT id, client_id, imei, iccid, upload_endpoint, firmware_version, upload_time, image_path, status, lease_token, result_hash
         FROM device_data WHERE id = :id'
    );
    $review = $connection->prepare(
        "UPDATE device_data SET status = 2, classification = 'review', confidence = :confidence,
         readability = :readability, needle_angle = :needle_angle, green_interval = :green_interval,
         model_version = :model_version, reason = :reason, review_reason = :reason,
         reason_text = :reason_text, reasons_json = :reasons_json,
         measurement_details_json = :measurement_details_json, dial_background_json = :dial_background_json,
         annotation_path = :annotation_path,
         result_hash = :result_hash, leased_at = NULL
         WHERE id = :id AND status = 1 AND lease_token = :lease_token"
    );
    $delete = $connection->prepare(
        'DELETE FROM device_data WHERE id = :id AND status = 1 AND lease_token = :lease_token'
    );

    $results = [];
    $success = 0;
    $errors = 0;
    // 每条结果独立事务：单条失败不会阻塞同批次的其他已领取图片。
    foreach ($items as $item) {
        $annotation_created = false;
        $annotation_path = null;
        $transaction_started = false;
        try {
            $connection->exec('BEGIN IMMEDIATE');
            $transaction_started = true;
            $existing = existing_result($connection, $item['lease_token']);
            if ($existing !== null) {
                // 旧记录的原判可能为空，结果哈希本身已涵盖分类、原图 ID 和租约。
                if (($existing['machine_classification'] !== null && $existing['machine_classification'] !== $item['classification'])
                    || !hash_equals((string)$existing['result_hash'], $item['result_hash'])) {
                    throw new DomainException('lease_token 已用于不同结果');
                }
                $connection->exec('COMMIT');
                $results[] = ['image_id' => $item['image_id'], 'status' => 'already_applied', 'classification' => $item['classification']];
                $success++;
                continue;
            }

            $select->execute([':id' => $item['image_id']]);
            $image = $select->fetch(PDO::FETCH_ASSOC);
            $select->closeCursor();
            if (!$image) {
                throw new UnexpectedValueException('记录不存在或租约结果不可重放');
            }
            if ((int)$image['status'] === 2 && $image['lease_token'] === $item['lease_token']) {
                if ($item['classification'] === 'review' && hash_equals((string)$image['result_hash'], $item['result_hash'])) {
                    $connection->exec('COMMIT');
                    $results[] = ['image_id' => $item['image_id'], 'status' => 'already_applied', 'classification' => 'review'];
                    $success++;
                    continue;
                }
                throw new DomainException('lease_token 已用于不同复核结果');
            }
            if ((int)$image['status'] !== 1 || !hash_equals((string)$image['lease_token'], $item['lease_token'])) {
                throw new OutOfBoundsException('stale_lease');
            }

            // Check the lease before creating any files; retries use the same hash.
            [$annotation_path, $annotation_created] = persist_result_annotation(__DIR__, $item);

            $parameters = [
                ':id' => $item['image_id'], ':lease_token' => $item['lease_token'],
                ':confidence' => $item['confidence'], ':readability' => $item['readability'],
                ':needle_angle' => $item['needle_angle'], ':green_interval' => $item['green_interval'],
                ':model_version' => $item['model_version'], ':reason' => $item['reason'],
                ':result_hash' => $item['result_hash'],
                ':reason_text' => $item['reason_text'], ':reasons_json' => $item['reasons_json'],
                ':measurement_details_json' => $item['measurement_details_json'],
                ':dial_background_json' => $item['dial_background_json'], ':annotation_path' => $annotation_path,
            ];
            // review 留在主库，abnormal 写入异常库等待人工确认。人工结论和时间默认为 NULL。
            if ($item['classification'] === 'review') {
                $review->execute($parameters);
                if ($review->rowCount() !== 1) {
                    throw new OutOfBoundsException('stale_lease');
                }
            } else {
                $schema = $item['classification'] === 'normal' ? 'normaldb' : 'abnormaldb';
                $statement = $connection->prepare(sprintf(
                    'INSERT INTO %s.classified_images
                     (original_id, client_id, imei, iccid, upload_endpoint, firmware_version, machine_classification,
                      upload_time, image_path, confidence, readability, needle_angle,
                      green_interval, model_version, reason, lease_token, result_hash,
                      reason_text, reasons_json, measurement_details_json, dial_background_json, annotation_path, classified_at)
                     VALUES (:original_id, :client_id, :imei, :iccid, :upload_endpoint, :firmware_version, :machine_classification,
                      :upload_time, :image_path, :confidence, :readability,
                      :needle_angle, :green_interval, :model_version, :reason, :lease_token, :result_hash,
                      :reason_text, :reasons_json, :measurement_details_json, :dial_background_json, :annotation_path, CURRENT_TIMESTAMP)',
                    $schema
                ));
                $statement->execute([
                    ':original_id' => $image['id'], ':client_id' => $image['client_id'],
                    ':imei' => $image['imei'], ':iccid' => $image['iccid'],
                    ':upload_endpoint' => $image['upload_endpoint'], ':firmware_version' => $image['firmware_version'],
                    ':machine_classification' => $item['classification'],
                    ':upload_time' => $image['upload_time'], ':image_path' => $image['image_path'],
                    ':confidence' => $item['confidence'], ':readability' => $item['readability'],
                    ':needle_angle' => $item['needle_angle'], ':green_interval' => $item['green_interval'],
                    ':model_version' => $item['model_version'], ':reason' => $item['reason'],
                    ':lease_token' => $item['lease_token'], ':result_hash' => $item['result_hash'],
                    ':reason_text' => $item['reason_text'], ':reasons_json' => $item['reasons_json'],
                    ':measurement_details_json' => $item['measurement_details_json'],
                    ':dial_background_json' => $item['dial_background_json'], ':annotation_path' => $annotation_path,
                ]);
                $delete->execute([':id' => $item['image_id'], ':lease_token' => $item['lease_token']]);
                if ($delete->rowCount() !== 1) {
                    throw new OutOfBoundsException('stale_lease');
                }
            }
            $connection->exec('COMMIT');
            $results[] = ['image_id' => $item['image_id'], 'status' => 'success', 'classification' => $item['classification']];
            $success++;
        } catch (Throwable $error) {
            // BEGIN IMMEDIATE 通过 SQL 手动开启，部分 PDO SQLite 版本不会更新 inTransaction()。
            if ($transaction_started) {
                $connection->exec('ROLLBACK');
            }
            if ($annotation_created && $annotation_path !== null) {
                @unlink(__DIR__ . '/' . $annotation_path);
            }
            error_log('分类项提交失败: ' . $error->getMessage());
            $results[] = [
                'image_id' => $item['image_id'],
                'status' => 'error',
                'message' => $error instanceof OutOfBoundsException ? 'stale_lease' : 'classification_failed',
            ];
            $errors++;
        }
    }

    echo json_encode([
        'code' => 'OK',
        'message' => $errors ? '部分结果提交失败' : '分类完成',
        'data' => ['total' => count($items), 'success' => $success, 'error' => $errors, 'results' => $results],
    ], JSON_UNESCAPED_UNICODE);
} catch (Throwable $error) {
    if (isset($connection) && $connection->inTransaction()) {
        $connection->exec('ROLLBACK');
    }
    error_log('分类提交失败: ' . $error->getMessage());
    http_response_code(500);
    echo json_encode(['code' => 'ERROR', 'message' => '分类提交失败'], JSON_UNESCAPED_UNICODE);
}
?>
