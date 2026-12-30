<?php
/* 可重复执行的 SQLite 迁移入口：创建缺失表和索引，并只补充不存在的列。 */
header('Content-Type: application/json; charset=utf-8');

const DEVICE_REVIEW_MIGRATION = '2026-12-26-device-identifiers-review-v3';

$database_dir = __DIR__ . '/database';
if (!is_dir($database_dir) && !mkdir($database_dir, 0755, true) && !is_dir($database_dir)) {
    http_response_code(500);
    echo json_encode(['code' => 'ERROR', 'message' => '数据库目录创建失败'], JSON_UNESCAPED_UNICODE);
    exit;
}

function connection_for(string $path): PDO
{
    $connection = new PDO('sqlite:' . $path);
    $connection->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
    $connection->exec('PRAGMA busy_timeout = 5000');
    return $connection;
}

function column_names(PDO $connection, string $table): array
{
    $columns = [];
    foreach ($connection->query('PRAGMA table_info(' . $table . ')') as $row) {
        $columns[strtolower($row['name'])] = true;
    }
    return $columns;
}

function add_columns(PDO $connection, string $table, array $definitions): array
{
    // SQLite 的 ALTER TABLE 仅用于增列；已存在的列保持不变。
    $existing = column_names($connection, $table);
    $added = [];
    foreach ($definitions as $name => $definition) {
        if (isset($existing[$name])) {
            continue;
        }
        $connection->exec("ALTER TABLE $table ADD COLUMN $name $definition");
        $added[] = $name;
    }
    return $added;
}

function migrate_main(string $path): array
{
    // 主库保存待领取、租约中及待人工复核的上传记录。
    $connection = connection_for($path);
    $connection->exec('BEGIN IMMEDIATE');
    try {
        $connection->exec("CREATE TABLE IF NOT EXISTS device_data (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            client_id TEXT NOT NULL,
            upload_time TEXT NOT NULL,
            image_path TEXT,
            status INTEGER NOT NULL DEFAULT 0,
            created_at DATETIME DEFAULT CURRENT_TIMESTAMP
        )");
        $added = add_columns($connection, 'device_data', [
            'imei' => 'TEXT',
            'iccid' => 'TEXT',
            'upload_endpoint' => 'TEXT',
            'firmware_version' => 'TEXT',
            'status' => 'INTEGER NOT NULL DEFAULT 0',
            'lease_token' => 'TEXT',
            'leased_at' => 'TEXT',
            'review_reason' => 'TEXT',
            'device_model' => 'TEXT',
            'classification' => 'TEXT',
            'confidence' => 'REAL',
            'readability' => 'REAL',
            'needle_angle' => 'REAL',
            'green_interval' => 'TEXT',
            'model_version' => 'TEXT',
            'reason' => 'TEXT',
            'result_hash' => 'TEXT',
            'reason_text' => 'TEXT',
            'reasons_json' => 'TEXT',
            'measurement_details_json' => 'TEXT',
            'dial_background_json' => 'TEXT',
            'annotation_path' => 'TEXT',
        ]);
        $connection->exec("CREATE TABLE IF NOT EXISTS schema_migrations (
            version TEXT PRIMARY KEY,
            applied_at DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP
        )");
        $connection->exec('CREATE INDEX IF NOT EXISTS idx_device_claim ON device_data(status, leased_at, created_at)');
        $connection->exec('CREATE INDEX IF NOT EXISTS idx_device_client_claim ON device_data(client_id, status, leased_at, created_at)');
        $connection->exec('CREATE INDEX IF NOT EXISTS idx_device_upload_time ON device_data(upload_time)');
        $connection->exec('CREATE INDEX IF NOT EXISTS idx_device_client_time ON device_data(client_id, upload_time)');
        $connection->exec('UPDATE device_data SET status = 0 WHERE status IS NULL');
        $connection->exec("UPDATE device_data SET status = 0, lease_token = NULL, leased_at = NULL
                           WHERE status = 1 AND (lease_token IS NULL OR leased_at IS NULL)");
        $statement = $connection->prepare('INSERT OR IGNORE INTO schema_migrations(version) VALUES (?)');
        $statement->execute(['2026-09-17-gauge-v1']);
        $statement->execute(['2026-11-02-recognition-details-v2']);
        $statement->execute([DEVICE_REVIEW_MIGRATION]);
        $statement->execute(['upload-metadata-v4']);
        $connection->exec('COMMIT');
        return $added;
    } catch (Throwable $error) {
        $connection->exec('ROLLBACK');
        throw $error;
    }
}

function migrate_classified(string $path, string $classification): array
{
    // 正常、异常归档库共用此结构，并按 original_id 与 lease_token 防止重复写入。
    $connection = connection_for($path);
    $connection->exec('BEGIN IMMEDIATE');
    try {
        $connection->exec("CREATE TABLE IF NOT EXISTS classified_images (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            original_id INTEGER NOT NULL,
            client_id TEXT NOT NULL,
            upload_time TEXT NOT NULL,
            image_path TEXT NOT NULL,
            confidence REAL,
            readability REAL,
            needle_angle REAL,
            green_interval TEXT,
            model_version TEXT,
            reason TEXT,
            lease_token TEXT,
            classified_at DATETIME DEFAULT CURRENT_TIMESTAMP
        )");
        $added = add_columns($connection, 'classified_images', [
            'imei' => 'TEXT',
            'iccid' => 'TEXT',
            'upload_endpoint' => 'TEXT',
            'firmware_version' => 'TEXT',
            'machine_classification' => 'TEXT',
            'human_decision' => 'TEXT',
            'reviewed_at' => 'DATETIME',
            'confidence' => 'REAL',
            'readability' => 'REAL',
            'needle_angle' => 'REAL',
            'green_interval' => 'TEXT',
            'model_version' => 'TEXT',
            'reason' => 'TEXT',
            'lease_token' => 'TEXT',
            'result_hash' => 'TEXT',
            'reason_text' => 'TEXT',
            'reasons_json' => 'TEXT',
            'measurement_details_json' => 'TEXT',
            'dial_background_json' => 'TEXT',
            'annotation_path' => 'TEXT',
            'classified_at' => 'DATETIME',
        ]);
        $connection->exec("CREATE TABLE IF NOT EXISTS schema_migrations (
            version TEXT PRIMARY KEY,
            applied_at DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP
        )");
        $connection->exec('CREATE INDEX IF NOT EXISTS idx_classified_client ON classified_images(client_id)');
        $connection->exec('CREATE INDEX IF NOT EXISTS idx_classified_upload_time ON classified_images(upload_time)');
        $connection->exec('CREATE INDEX IF NOT EXISTS idx_classified_client_time ON classified_images(client_id, upload_time)');
        $connection->exec('CREATE UNIQUE INDEX IF NOT EXISTS uq_classified_original ON classified_images(original_id)');
        $connection->exec("CREATE UNIQUE INDEX IF NOT EXISTS uq_classified_lease
                           ON classified_images(lease_token) WHERE lease_token IS NOT NULL");
        $statement = $connection->prepare('INSERT OR IGNORE INTO schema_migrations(version) VALUES (?)');
        $statement->execute(['2026-09-17-gauge-v1']);
        $statement->execute(['2026-11-02-recognition-details-v2']);
        $statement->execute([DEVICE_REVIEW_MIGRATION]);
        $statement->execute(['upload-metadata-v4']);
        if ($statement->rowCount() === 1) {
            // 旧版只有从复核队列人工归档的记录带此标记。自动归档的异常仍须确认。
            $backfill = $connection->prepare("UPDATE classified_images SET
                machine_classification = CASE WHEN reason GLOB 'manual_override:*' THEN 'review' ELSE :archive END,
                human_decision = CASE WHEN reason GLOB 'manual_override:*' THEN :archive END,
                reviewed_at = CASE WHEN reason GLOB 'manual_override:*' THEN classified_at END
                WHERE machine_classification IS NULL AND human_decision IS NULL");
            $backfill->execute([':archive' => $classification]);
        }
        $connection->exec('COMMIT');
        return $added;
    } catch (Throwable $error) {
        $connection->exec('ROLLBACK');
        throw $error;
    }
}

try {
    require_once __DIR__ . '/control_store.php';
    control_db();
    $changes = [
        'main' => migrate_main($database_dir . '/audio_camera.db'),
        'normal' => migrate_classified($database_dir . '/audio_camera_normal.db', 'normal'),
        'abnormal' => migrate_classified($database_dir . '/audio_camera_abnormal.db', 'abnormal'),
    ];
    echo json_encode(['code' => 'OK', 'message' => '数据库迁移完成', 'added_columns' => $changes], JSON_UNESCAPED_UNICODE);
} catch (Throwable $error) {
    error_log('数据库迁移失败: ' . $error->getMessage());
    http_response_code(500);
    echo json_encode(['code' => 'ERROR', 'message' => '数据库迁移失败'], JSON_UNESCAPED_UNICODE);
}
?>
