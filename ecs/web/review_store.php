<?php
/* 网页与小程序共用的数据库连接、路径检查和人工复核事务。 */
require_once __DIR__ . '/recognition_details.php';
require_once __DIR__ . '/control_store.php';
function db_paths(string $base): array
{
    return [
        'main' => $base . '/database/audio_camera.db',
        'normal' => $base . '/database/audio_camera_normal.db',
        'abnormal' => $base . '/database/audio_camera_abnormal.db',
    ];
}

function open_db(string $path): PDO
{
    $db = new PDO('sqlite:' . $path);
    $db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
    $db->exec('PRAGMA busy_timeout = 5000');
    return $db;
}

function json_response(string $code, string $message, array $data = [], int $status = 200): void
{
    http_response_code($status);
    header('Content-Type: application/json; charset=utf-8');
    echo json_encode(['code' => $code, 'message' => $message, 'data' => $data], JSON_UNESCAPED_UNICODE);
    exit;
}

function clean_ids($value): array
{
    if (!is_array($value)) {
        return [];
    }
    $ids = [];
    foreach ($value as $id) {
        $validated = filter_var($id, FILTER_VALIDATE_INT);
        if ($validated !== false && $validated > 0) {
            $ids[(int)$validated] = true;
        }
    }
    return array_keys($ids);
}

function safe_image_path(string $base, $relative): ?string
{
    if (safe_local_image_url($relative) === null) return null;
    $upload_root = realpath($base . '/audio_camera');
    $resolved = realpath($base . '/' . $relative);
    if ($upload_root === false || $resolved === false || !str_starts_with($resolved, $upload_root . DIRECTORY_SEPARATOR)) return null;
    return $resolved;
}

function image_is_referenced(string $path, array $paths): bool
{
    // 记录删除后再检查三套数据库，避免误删仍被其他分类记录引用的图片。
    $sources = [
        [$paths['main'], 'device_data'],
        [$paths['normal'], 'classified_images'],
        [$paths['abnormal'], 'classified_images'],
    ];
    foreach ($sources as [$db_path, $table]) {
        if (!file_exists($db_path)) {
            continue;
        }
        try {
            $database = open_db($db_path);
            $columns = $database->query("PRAGMA table_info($table)")->fetchAll(PDO::FETCH_COLUMN, 1);
            $where = in_array('annotation_path', $columns, true) ? 'image_path = ? OR annotation_path = ?' : 'image_path = ?';
            $statement = $database->prepare("SELECT COUNT(*) FROM $table WHERE $where");
            $statement->execute(in_array('annotation_path', $columns, true) ? [$path, $path] : [$path]);
            if ((int)$statement->fetchColumn() > 0) {
                return true;
            }
        } catch (Throwable $error) {
            error_log('图片引用检查失败: ' . $error->getMessage());
            return true;
        }
    }
    return false;
}

function manual_review(int $id, string $classification, array $paths, bool $from_abnormal): void
{
    if (!in_array($classification, ['normal', 'abnormal'], true)) {
        json_response('ERROR', '人工结论无效', [], 400);
    }
    // 两种队列使用各自的本地 id。用同一事务完成判定和跨库移动，保留机器结果供 Worker 重试。
    $source = $from_abnormal ? 'abnormal' : 'main';
    // 按 Worker 的主库、正常库、异常库顺序加锁，避免改判时与批量回写互相等待。
    $table = $from_abnormal ? 'abnormaldb.classified_images' : 'main.device_data';
    $dest = $classification === 'normal' ? 'normaldb' : 'abnormaldb';
    $where = $from_abnormal ? 'id = :id AND human_decision IS NULL' : 'id = :id AND status = 2';
    $started = false;
    try {
        $db = open_db($paths['main']);
        $db->exec('PRAGMA journal_mode = DELETE');
        foreach (['normal', 'abnormal'] as $archive) {
            if ($archive !== $source && $archive !== $classification) continue;
            $schema = $archive . 'db';
            $db->exec('ATTACH DATABASE ' . $db->quote($paths[$archive]) . ' AS ' . $schema);
            $db->exec("PRAGMA $schema.journal_mode = DELETE");
        }
        $db->exec('BEGIN IMMEDIATE');
        $started = true;
        if ($from_abnormal && $classification === 'abnormal') {
            $update = $db->prepare("UPDATE abnormaldb.classified_images SET human_decision = 'abnormal',
                                    reviewed_at = CURRENT_TIMESTAMP WHERE $where");
            $update->execute([':id' => $id]);
            $changed = $update->rowCount();
        } else {
            // 不复制归档库的自增主键，防止与目标库中无关的图片冲突。
            $columns = 'client_id, imei, iccid, upload_time, image_path, confidence, readability,
                        needle_angle, green_interval, model_version, reason, lease_token, result_hash,
                        reason_text, reasons_json, measurement_details_json, dial_background_json, annotation_path';
            $origin = $from_abnormal ? 'original_id, classified_at, machine_classification'
                                     : "id, CURRENT_TIMESTAMP, 'review'";
            $insert = $db->prepare("INSERT INTO $dest.classified_images
                (original_id, classified_at, machine_classification, $columns, human_decision, reviewed_at)
                SELECT $origin, $columns, :decision, CURRENT_TIMESTAMP FROM $table WHERE $where");
            $insert->execute([':id' => $id, ':decision' => $classification]);
            if ($insert->rowCount() !== 1) {
                throw new OutOfBoundsException('该记录已不在复核队列');
            }
            $delete = $db->prepare("DELETE FROM $table WHERE $where");
            $delete->execute([':id' => $id]);
            $changed = $delete->rowCount();
        }
        if ($changed !== 1) {
            throw new OutOfBoundsException('该记录已被处理');
        }
        $db->exec('COMMIT');
        $started = false;
        json_response('OK', $classification === 'normal' ? '已人工确认为正常' : '已人工确认为异常');
    } catch (Throwable $error) {
        if ($started) {
            $db->exec('ROLLBACK');
        }
        error_log('人工复核失败: ' . $error->getMessage());
        json_response('ERROR', '复核未生效，请刷新检查记录或联系管理员', [], 409);
    }
}

