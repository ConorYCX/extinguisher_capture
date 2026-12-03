<?php
/* 管理页面及其 AJAX 操作：查询队列、执行人工确认，并安全清理无引用图片。 */
require_once __DIR__ . '/recognition_details.php';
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

function manual_review(int $id, string $classification, array $paths): void
{
    // 人工结论将 review 记录移入对应归档库；状态条件防止与 Worker 并发冲突。
    if (!in_array($classification, ['normal', 'abnormal'], true)) {
        json_response('ERROR', '人工结论无效', [], 400);
    }
    $db = open_db($paths['main']);
    $target = $classification === 'normal' ? $paths['normal'] : $paths['abnormal'];
    $schema = $classification === 'normal' ? 'normaldb' : 'abnormaldb';
    try {
        $db->exec('PRAGMA journal_mode = DELETE');
        $db->exec('ATTACH DATABASE ' . $db->quote($target) . ' AS ' . $schema);
        $db->exec("PRAGMA $schema.journal_mode = DELETE");
        $db->exec('BEGIN IMMEDIATE');
        $statement = $db->prepare('SELECT * FROM device_data WHERE id = ? AND status = 2');
        $statement->execute([$id]);
        $row = $statement->fetch(PDO::FETCH_ASSOC);
        if (!$row) {
            throw new OutOfBoundsException('该记录已不在复核队列');
        }
        $reason = 'manual_override:' . ($row['reason'] ?: 'human_review');
        $token = $row['lease_token'] ?: hash('sha256', 'manual:' . $id . ':' . microtime(true));
        $hash = hash('sha256', $classification . ':' . $token . ':' . $reason);
        $insert = $db->prepare("INSERT INTO $schema.classified_images
            (original_id, client_id, upload_time, image_path, confidence, readability, needle_angle,
             green_interval, model_version, reason, lease_token, result_hash,
             reason_text, reasons_json, measurement_details_json, dial_background_json, annotation_path, classified_at)
            VALUES (:original_id, :client_id, :upload_time, :image_path, :confidence, :readability,
             :needle_angle, :green_interval, :model_version, :reason, :lease_token, :result_hash,
             :reason_text, :reasons_json, :measurement_details_json, :dial_background_json, :annotation_path, CURRENT_TIMESTAMP)");
        $insert->execute([
            ':original_id' => $row['id'], ':client_id' => $row['client_id'],
            ':upload_time' => $row['upload_time'], ':image_path' => $row['image_path'],
            ':confidence' => $row['confidence'], ':readability' => $row['readability'],
            ':needle_angle' => $row['needle_angle'], ':green_interval' => $row['green_interval'],
            ':model_version' => $row['model_version'], ':reason' => $reason,
            ':lease_token' => $token, ':result_hash' => $hash,
            ':reason_text' => '人工确认为' . ($classification === 'normal' ? '正常。' : '异常。') . ' 原识别说明：' . result_reason_text($row),
            ':reasons_json' => json_encode(array_merge(['manual_override'], json_decode($row['reasons_json'] ?? '[]', true) ?: []), JSON_UNESCAPED_UNICODE),
            ':measurement_details_json' => $row['measurement_details_json'] ?? null,
            ':dial_background_json' => $row['dial_background_json'] ?? null,
            ':annotation_path' => $row['annotation_path'] ?? null,
        ]);
        $delete = $db->prepare('DELETE FROM device_data WHERE id = ? AND status = 2');
        $delete->execute([$id]);
        if ($delete->rowCount() !== 1) {
            throw new RuntimeException('复核记录状态已变化');
        }
        $db->exec('COMMIT');
        json_response('OK', $classification === 'normal' ? '已人工确认为正常' : '已人工确认为异常');
    } catch (Throwable $error) {
        if ($db->inTransaction()) {
            $db->exec('ROLLBACK');
        }
        error_log('人工复核失败: ' . $error->getMessage());
        json_response('ERROR', '人工复核失败：记录可能已变化', [], 409);
    }
}

function delete_records(string $view, array $ids, array $paths): void
{
    // 先删除数据库记录，再删除已无任何引用的图片文件。
    if (empty($ids)) {
        json_response('ERROR', '请选择要删除的记录', [], 400);
    }
    if (!in_array($view, ['pending', 'review', 'normal', 'abnormal'], true)) {
        json_response('ERROR', '记录视图无效', [], 400);
    }
    $is_main = in_array($view, ['pending', 'review'], true);
    $path = $is_main ? $paths['main'] : ($view === 'normal' ? $paths['normal'] : $paths['abnormal']);
    $table = $is_main ? 'device_data' : 'classified_images';
    if (!file_exists($path)) {
        json_response('ERROR', '数据库文件不存在', [], 404);
    }
    $db = open_db($path);
    $placeholders = implode(',', array_fill(0, count($ids), '?'));
    $scope = $view === 'pending' ? ' AND status IN (0, 1)' : ($view === 'review' ? ' AND status = 2' : '');
    try {
        $db->exec('BEGIN IMMEDIATE');
        if ($is_main) {
            $leased = $db->prepare("SELECT COUNT(*) FROM device_data WHERE id IN ($placeholders) AND status = 1");
            $leased->execute($ids);
            if ((int)$leased->fetchColumn() > 0) {
                throw new DomainException('租约处理中的图片不能删除，请等待处理或租约过期');
            }
        }
        $select = $db->prepare("SELECT image_path, annotation_path FROM $table WHERE id IN ($placeholders)$scope");
        $select->execute($ids);
        $image_paths = [];
        foreach ($select->fetchAll(PDO::FETCH_ASSOC) as $selected) {
            foreach (['image_path', 'annotation_path'] as $column) {
                if (!empty($selected[$column])) $image_paths[$selected[$column]] = $selected[$column];
            }
        }
        $delete = $db->prepare("DELETE FROM $table WHERE id IN ($placeholders)$scope");
        $delete->execute($ids);
        $records = $delete->rowCount();
        $db->exec('COMMIT');

        $files = 0;
        $retained = 0;
        foreach ($image_paths as $image_path) {
            if (image_is_referenced($image_path, $paths)) {
                $retained++;
                continue;
            }
            $full_path = safe_image_path(__DIR__, $image_path);
            if ($full_path !== null && file_exists($full_path) && @unlink($full_path)) {
                $files++;
            }
        }
        json_response('OK', "已删除 $records 条记录，清理 $files 张无引用图片，保留 $retained 张仍被引用图片", [
            'records' => $records, 'files_deleted' => $files, 'files_retained' => $retained,
        ]);
    } catch (DomainException $error) {
        if ($db->inTransaction()) {
            $db->exec('ROLLBACK');
        }
        json_response('ERROR', $error->getMessage(), [], 409);
    } catch (Throwable $error) {
        if ($db->inTransaction()) {
            $db->exec('ROLLBACK');
        }
        error_log('删除失败: ' . $error->getMessage());
        json_response('ERROR', '删除失败', [], 500);
    }
}

$paths = db_paths(__DIR__);
if ($_SERVER['REQUEST_METHOD'] === 'POST') {
    $action = (string)($_POST['action'] ?? '');
    if ($action === 'review') {
        $id = filter_var($_POST['id'] ?? null, FILTER_VALIDATE_INT);
        if ($id === false || $id <= 0) {
            json_response('ERROR', '复核记录 ID 无效', [], 400);
        }
        manual_review((int)$id, (string)($_POST['classification'] ?? ''), $paths);
    }
    if ($action === 'delete') {
        $ids = clean_ids(json_decode((string)($_POST['ids'] ?? '[]'), true));
        delete_records((string)($_POST['db_type'] ?? 'pending'), $ids, $paths);
    }
    json_response('ERROR', '操作无效', [], 400);
}

$view = (string)($_GET['db'] ?? 'pending');
if (!in_array($view, ['pending', 'review', 'normal', 'abnormal'], true)) {
    $view = 'pending';
}
$client_id = trim((string)($_GET['client_id'] ?? ''));
$limit = max(1, min((int)($_GET['limit'] ?? 50), 100));
$page = max(1, (int)($_GET['page'] ?? 1));
$offset = ($page - 1) * $limit;
$is_main = in_array($view, ['pending', 'review'], true);
$current_path = $is_main ? $paths['main'] : $paths[$view];
$table = $is_main ? 'device_data' : 'classified_images';
$title = ['pending' => '待检测', 'review' => '待人工复核', 'normal' => '正常', 'abnormal' => '异常'][$view];
$rows = [];
$devices = [];
$total = 0;
$error = null;

try {
    if (file_exists($current_path)) {
        $db = open_db($current_path);
        $conditions = [];
        $params = [];
        if ($view === 'pending') {
            $conditions[] = 'status IN (0, 1)';
        } elseif ($view === 'review') {
            $conditions[] = 'status = 2';
        }
        if ($client_id !== '') {
            $conditions[] = 'client_id = :client_id';
            $params[':client_id'] = $client_id;
        }
        $where = $conditions ? ' WHERE ' . implode(' AND ', $conditions) : '';
        $count = $db->prepare("SELECT COUNT(*) FROM $table$where");
        $count->execute($params);
        $total = (int)$count->fetchColumn();
        $query = $db->prepare("SELECT * FROM $table$where ORDER BY id DESC LIMIT :limit OFFSET :offset");
        foreach ($params as $name => $value) {
            $query->bindValue($name, $value, PDO::PARAM_STR);
        }
        $query->bindValue(':limit', $limit, PDO::PARAM_INT);
        $query->bindValue(':offset', $offset, PDO::PARAM_INT);
        $query->execute();
        $rows = $query->fetchAll(PDO::FETCH_ASSOC);
        $device_query = $db->query("SELECT DISTINCT client_id FROM $table ORDER BY client_id");
        $devices = $device_query->fetchAll(PDO::FETCH_COLUMN);
    }
} catch (Throwable $exception) {
    error_log('管理页查询失败: ' . $exception->getMessage());
    $error = '数据库查询失败，请先执行迁移并检查服务日志';
}

function count_view(string $view, array $paths): int
{
    try {
        if ($view === 'pending' || $view === 'review') {
            if (!file_exists($paths['main'])) return 0;
            $status = $view === 'pending' ? 'status IN (0, 1)' : 'status = 2';
            return (int)open_db($paths['main'])->query("SELECT COUNT(*) FROM device_data WHERE $status")->fetchColumn();
        }
        if (!file_exists($paths[$view])) return 0;
        return (int)open_db($paths[$view])->query('SELECT COUNT(*) FROM classified_images')->fetchColumn();
    } catch (Throwable $error) {
        return 0;
    }
}

function h($value): string
{
    return htmlspecialchars((string)$value, ENT_QUOTES, 'UTF-8');
}

function status_text(array $row): string
{
    return match ((int)($row['status'] ?? -1)) {
        0 => '待领取', 1 => '检测中', 2 => '待复核', default => '已分类',
    };
}

function classification_text($classification): string
{
    return ['normal' => '正常', 'abnormal' => '异常', 'review' => '待人工复核', 'pending' => '待检测'][$classification] ?? '待检测';
}

$pages = max(1, (int)ceil($total / $limit));
?>
<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>灭火器压力检测管理</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#f3f5f7;color:#20252b;font-family:"Microsoft YaHei",Arial,sans-serif}.shell{max-width:1500px;margin:auto;padding:20px}.top{display:flex;align-items:center;justify-content:space-between;margin-bottom:18px}.top h1{font-size:22px;letter-spacing:0;margin:0;word-break:keep-all}.tabs{display:flex;gap:4px;border-bottom:1px solid #ccd2d8;margin-bottom:16px}.tab{border:0;background:transparent;padding:10px 14px;cursor:pointer;color:#56606a}.tab.active{color:#086b46;border-bottom:3px solid #16835d;font-weight:700}.toolbar{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:14px}.toolbar select,.toolbar button{height:34px;border:1px solid #bcc5cd;background:#fff;padding:0 10px}.toolbar button{cursor:pointer}.panel{background:#fff;border:1px solid #d9dee3;border-radius:6px;overflow:auto}.summary{padding:12px 14px;border-bottom:1px solid #e1e5e8;color:#59636d}.error{color:#a32323}.table{width:100%;border-collapse:collapse;min-width:1120px}.table th,.table td{border-bottom:1px solid #e5e8eb;padding:9px 10px;text-align:left;vertical-align:middle;font-size:13px}.table th{background:#f7f8f9;color:#46515b}.thumb{display:block;width:96px;height:72px;object-fit:contain;background:#f7f8f9;border:1px solid #d5dadd;cursor:pointer}.result{width:300px;max-width:300px;line-height:18px}.result-line{white-space:nowrap;overflow:hidden;text-overflow:ellipsis}.muted{color:#68727b}.btn{border:1px solid #aeb7bf;background:white;padding:6px 9px;cursor:pointer}.btn.danger{color:#a32323;border-color:#d9abab}.btn.good{color:#086b46;border-color:#8fc4b1}.btn.warn{color:#8a4c00;border-color:#d8b37d}.actions{display:flex;gap:6px;flex-wrap:wrap}.pager{display:flex;justify-content:center;gap:5px;padding:14px}.pager a{padding:6px 9px;border:1px solid #ccd2d8;color:#245c8d;text-decoration:none}.toast{position:fixed;right:20px;bottom:20px;max-width:460px;background:#20252b;color:white;padding:12px 16px;border-radius:5px;opacity:0;pointer-events:none;transition:opacity .2s}.toast.show{opacity:1}.toast.error{background:#9f2626}.modal{display:none;position:fixed;inset:0;background:rgba(0,0,0,.82);align-items:center;justify-content:center;z-index:10}.modal.show{display:flex}.modal img{max-width:92vw;max-height:92vh}.empty{padding:40px;text-align:center;color:#68727b}@media(max-width:700px){.shell{padding:10px}.top{display:block}.top .muted{display:block;margin-top:5px}.tabs{overflow:auto}.tab{white-space:nowrap}}
</style>
</head>
<body>
<main class="shell">
<div class="top"><h1>灭火器压力检测管理</h1><span class="muted">对照原图、标注结果和原因进行复核</span></div>
<nav class="tabs">
<?php foreach (['pending' => '待检测', 'review' => '待复核', 'normal' => '正常', 'abnormal' => '异常'] as $key => $label): ?>
<button class="tab <?= $view === $key ? 'active' : '' ?>" onclick="switchView('<?= $key ?>')"><?= $label ?> (<?= count_view($key, $paths) ?>)</button>
<?php endforeach; ?>
</nav>
<form class="toolbar" method="get">
<input type="hidden" name="db" value="<?= h($view) ?>">
<select name="client_id"><option value="">全部设备</option><?php foreach ($devices as $device): ?><option value="<?= h($device) ?>" <?= $client_id === $device ? 'selected' : '' ?>><?= h($device) ?></option><?php endforeach; ?></select>
<select name="limit"><?php foreach ([20,50,100] as $size): ?><option value="<?= $size ?>" <?= $limit === $size ? 'selected' : '' ?>>每页 <?= $size ?> 条</option><?php endforeach; ?></select>
<button type="submit">筛选</button><button type="button" onclick="location.reload()">刷新</button>
<?php if ($rows): ?><button type="button" class="btn danger" onclick="deleteSelected()">删除选中</button><?php endif; ?>
</form>
<section class="panel">
<div class="summary"><strong><?= h($title) ?></strong>，共 <?= $total ?> 条，第 <?= $page ?> / <?= $pages ?> 页<?php if ($error): ?> <span class="error"><?= h($error) ?></span><?php endif; ?></div>
<?php if (!$rows): ?><div class="empty">暂无数据</div><?php else: ?>
<table class="table"><thead><tr><th><input id="all" type="checkbox" onchange="toggleAll(this.checked)"></th><th>设备</th><th>上传时间</th><th>原图</th><th>识别结果图</th><th>状态</th><th>识别详情与原因</th><th>操作</th></tr></thead><tbody>
<?php foreach ($rows as $row): ?>
<tr><td><input class="row" type="checkbox" value="<?= (int)$row['id'] ?>"></td><td><?= h($row['client_id']) ?></td><td><?= h($row['upload_time']) ?></td>
<td><?php $original_url = safe_local_image_url($row['image_path'] ?? null); if ($original_url !== null): ?><img class="thumb" src="<?= h($original_url) ?>" onclick="preview(this.src)" alt="压力表原图" loading="lazy"><?php else: ?><span class="muted">无原图</span><?php endif; ?></td>
<td><?php $annotation_url = safe_local_image_url($row['annotation_path'] ?? null); if ($annotation_url !== null): ?><img class="thumb" src="<?= h($annotation_url) ?>" onclick="preview(this.src)" alt="表盘、绿色范围与指针标注图" loading="lazy"><?php else: ?><span class="muted">未生成／旧记录</span><?php endif; ?></td>
<td><?= h(status_text($row)) ?></td>
<td class="result"><?php $classification = $row['classification'] ?? $view; ?>
<div class="result-line"><strong><?= h(classification_text($classification)) ?></strong></div>
<?php if (in_array($classification, ['normal', 'abnormal', 'review'], true)): ?>
<div class="result-line" title="表盘与有效指针的 YOLO 检测分数取较小值，不代表分类正确率">置信度 <?= ($row['confidence'] ?? null) !== null ? h(number_format((float)$row['confidence'], 3)) : '—' ?></div>
<div class="result-line">指针 <?= ($row['needle_angle'] ?? null) !== null ? h(number_format((float)$row['needle_angle'], 1)) . '°' : '未识别' ?>，绿区 <?= h($row['green_interval'] ?? '[]（未识别）') ?></div>
<?php if (in_array($classification, ['abnormal', 'review'], true)): ?><div class="result-line" title="<?= h(result_reason_text($row)) ?>">原因：<?= h(brief_result_reason($row)) ?></div><?php endif; ?>
<?php endif; ?></td>
<td><div class="actions"><?php if ($view === 'review'): ?><button class="btn good" onclick="review(<?= (int)$row['id'] ?>,'normal')">确认正常</button><button class="btn warn" onclick="review(<?= (int)$row['id'] ?>,'abnormal')">确认异常</button><?php endif; ?><button class="btn danger" onclick="removeRows([<?= (int)$row['id'] ?>])">删除</button></div></td></tr>
<?php endforeach; ?>
</tbody></table>
<div class="pager"><?php if ($page > 1): ?><a href="?db=<?= h($view) ?>&client_id=<?= urlencode($client_id) ?>&limit=<?= $limit ?>&page=<?= $page-1 ?>">上一页</a><?php endif; ?><?php if ($page < $pages): ?><a href="?db=<?= h($view) ?>&client_id=<?= urlencode($client_id) ?>&limit=<?= $limit ?>&page=<?= $page+1 ?>">下一页</a><?php endif; ?></div>
<?php endif; ?>
</section>
</main>
<div id="modal" class="modal" onclick="this.classList.remove('show')"><img id="large" alt="压力表大图"></div><div id="toast" class="toast"></div>
<script>
const currentView=<?= json_encode($view) ?>;
function switchView(view){location.href='?db='+encodeURIComponent(view)+'&limit=<?= $limit ?>'}
function toggleAll(checked){document.querySelectorAll('.row').forEach(item=>item.checked=checked)}
function selected(){return [...document.querySelectorAll('.row:checked')].map(item=>Number(item.value))}
function notice(message,error=false){const el=document.getElementById('toast');el.textContent=message;el.classList.toggle('error',error);el.classList.add('show');setTimeout(()=>el.classList.remove('show'),2600)}
function preview(src){document.getElementById('large').src=src;document.getElementById('modal').classList.add('show')}
async function post(data){const body=new FormData();Object.entries(data).forEach(([key,value])=>body.append(key,typeof value==='string'?value:JSON.stringify(value)));const response=await fetch(location.href,{method:'POST',body});const payload=await response.json();if(!response.ok||payload.code!=='OK')throw new Error(payload.message||'操作失败');return payload}
async function review(id,classification){try{const payload=await post({action:'review',id:String(id),classification});notice(payload.message);setTimeout(()=>location.reload(),700)}catch(error){notice(error.message,true)}}
function deleteSelected(){const ids=selected();if(!ids.length){notice('请先选择记录',true);return}removeRows(ids)}
async function removeRows(ids){if(!confirm('确定删除记录，并清理不再被引用的图片吗？'))return;try{const payload=await post({action:'delete',db_type:currentView,ids});notice(payload.message);setTimeout(()=>location.reload(),700)}catch(error){notice(error.message,true)}}
document.addEventListener('keydown',event=>{if(event.key==='Escape')document.getElementById('modal').classList.remove('show')});
</script>
</body></html>
