<?php
declare(strict_types=1);
require_once __DIR__ . '/review_store.php';
header('Cache-Control: private, no-store');
header('X-Content-Type-Options: nosniff');
ini_set('display_errors', '0');

function mini_fail(int $status, string $message): void {
    json_response('ERROR', $message, [], $status);
}
function mini_text(string $key, string $default=''): string {
    $v = $_GET[$key] ?? $default;
    if (!is_string($v)) mini_fail(400, '参数格式错误');
    return trim($v);
}
function mini_int(string $key, int $default, int $max): int {
    $v = filter_var(mini_text($key, (string)$default), FILTER_VALIDATE_INT,
        ['options'=>['min_range'=>1, 'max_range'=>$max]]);
    if ($v === false) mini_fail(400, '整数参数越界');
    return $v;
}
function mini_record(string $view, array $r, bool $detail): array {
    $main = in_array($view, ['pending','review'], true);
    $data = [
        'id'=>(int)$r['id'], 'view'=>$view, 'client_id'=>$r['client_id'],
        'upload_time'=>$r['upload_time'], 'original_id'=>(int)($r['original_id'] ?? $r['id']),
        'machine_classification'=>$main ? ($r['classification'] ?? null) : ($r['machine_classification'] ?? null),
        'human_decision'=>$r['human_decision'] ?? null, 'reviewed_at'=>$r['reviewed_at'] ?? null,
        'needs_review'=>$view==='review' || ($view==='abnormal' && !isset($r['human_decision'])),
        'confidence'=>isset($r['confidence']) ? (float)$r['confidence'] : null,
        'reason_text'=>$r['reason_text'] ?? null,
        'has_photo'=>safe_local_image_url($r['image_path'] ?? null)!==null,
        'has_annotation'=>safe_local_image_url($r['annotation_path'] ?? null)!==null
    ];
    if ($detail) {
        foreach (['imei','iccid','reason','model_version','needle_angle','readability'] as $field)
            $data[$field]=$r[$field] ?? null;
    }
    return $data;
}

try {
    // The credential belongs on a trusted server or cloud function only.
    $read=(string)getenv('FIRECODE_MINI_READ_TOKEN');
    $write=(string)getenv('FIRECODE_MINI_REVIEW_TOKEN');
    $auth=$_SERVER['HTTP_AUTHORIZATION'] ?? '';
    if (strlen($read)<32 || ($write!=='' && ($write===$read || strlen($write)<32))) mini_fail(503,'接口未启用或密钥配置不完整');
    $canReview=$write!=='' && hash_equals('Bearer '.$write,$auth);
    if (!$canReview && !hash_equals('Bearer '.$read,$auth)) mini_fail(401,'身份校验失败');
    $action=mini_text('action','list');
    if (!in_array($action,['summary','devices','list','detail','image','review'],true)) mini_fail(400,'操作无效');
    if ($_SERVER['REQUEST_METHOD']!==($action==='review'?'POST':'GET')) mini_fail(405,'请求方法错误');
    $paths=db_paths(__DIR__);
    foreach ($paths as $path) if (!is_file($path)) mini_fail(503,'数据库尚未迁移');
    $scope=[
        'pending'=>['main','device_data','status IN (0,1)'],
        'review'=>['main','device_data','status=2'],
        'normal'=>['normal','classified_images','1=1'],
        'abnormal'=>['abnormal','classified_images','1=1'],
    ];
    if ($action==='review') {
        if (!$canReview) mini_fail(403,'需要复核权限');
        if (strtolower(trim(explode(';',$_SERVER['CONTENT_TYPE'] ?? '')[0]))!=='application/json') mini_fail(415,'需要 JSON');
        $body=file_get_contents('php://input',false,null,0,4097);
        if (strlen($body)>4096) mini_fail(413,'请求体过大');
        $b=json_decode($body,true,8);
        if (!is_array($b) || !in_array($b['view']??null,['review','abnormal'],true)
            || !is_int($b['id']??null) || $b['id']<1 || !in_array($b['decision']??null,['normal','abnormal'],true))
            mini_fail(400,'复核参数无效');
        manual_review($b['id'],$b['decision'],$paths,$b['view']==='abnormal');
        exit;
    }
    $client=mini_text('client_id');$day=mini_text('upload_date');
    if ($client!=='' && !valid_device_id($client)) mini_fail(400,'设备号无效');
    $args=[];$where='';
    if ($client!=='') { $where.=' AND client_id=:client'; $args[':client']=$client; }
    if ($day!=='') {
        if (!preg_match('/^(\d{4})-(\d{2})-(\d{2})$/D',$day,$m) || !checkdate((int)$m[2],(int)$m[3],(int)$m[1]))
            mini_fail(400,'上传日期无效');
        $where.=' AND upload_time>=:day AND upload_time<:next';
        $args[':day']=$day;
        $args[':next']=(new DateTimeImmutable($day,new DateTimeZone('UTC')))->modify('+1 day')->format('Y-m-d');
    }
    $page=mini_int('page',1,1000000);$limit=mini_int('limit',20,100);$offset=($page-1)*$limit;
    if ($action==='summary' || $action==='devices') {
        $counts=[];$devices=[];
        foreach ($scope as $key=>[$bucket,$table,$cond]) {
            $db=open_db($paths[$bucket]);
            if ($action==='summary') {
                $st=$db->prepare("SELECT COUNT(*) FROM $table WHERE $cond$where");
                $st->execute($args);$counts[$key]=(int)$st->fetchColumn();
                if ($key==='abnormal') {
                    $st=$db->prepare("SELECT COUNT(*) FROM $table WHERE human_decision IS NULL$where");
                    $st->execute($args);$counts['unconfirmed']=(int)$st->fetchColumn();
                }
            } else {
                $st=$db->prepare("SELECT DISTINCT client_id FROM $table WHERE $cond$where");
                $st->execute($args);
                while (($id=$st->fetchColumn())!==false) if ($id!==null && $id!=='') $devices[(string)$id]=(string)$id;
            }
        }
        if ($action==='summary') json_response('OK','查询成功',$counts);
        sort($devices,SORT_STRING);
        json_response('OK','查询成功',['items'=>array_slice($devices,$offset,$limit),'total'=>count($devices),'page'=>$page,'limit'=>$limit]);
    }
    $view=mini_text('view','abnormal');
    if (!isset($scope[$view])) mini_fail(400,'视图无效');
    [$bucket,$table,$cond]=$scope[$view];
    $db=open_db($paths[$bucket]);
    $unconfirmed=mini_text('unconfirmed','0');
    if (!in_array($unconfirmed,['0','1'],true) || ($view!=='abnormal' && $unconfirmed==='1')) mini_fail(400,'复核过滤无效');
    if ($unconfirmed==='1') $where.=' AND human_decision IS NULL';
    $sql=" FROM $table WHERE $cond$where";
    if ($action==='list') {
        $db->beginTransaction();
        $st=$db->prepare("SELECT COUNT(*)".$sql);$st->execute($args);$total=(int)$st->fetchColumn();
        $st=$db->prepare("SELECT *".$sql." ORDER BY upload_time DESC,id DESC LIMIT $limit OFFSET $offset");
        $st->execute($args);$items=[];
        while ($row=$st->fetch(PDO::FETCH_ASSOC)) $items[]=mini_record($view,$row,false);
        $db->commit();
        json_response('OK','查询成功',compact('items','total','page','limit'));
    }
    $args[':id']=mini_int('id',0,PHP_INT_MAX);
    $st=$db->prepare('SELECT *'.$sql.' AND id=:id');$st->execute($args);$row=$st->fetch(PDO::FETCH_ASSOC);
    if (!$row) mini_fail(404,'记录不存在或已转移');
    if ($action==='detail') json_response('OK','查询成功',mini_record($view,$row,true));
    $kind=mini_text('kind','original');
    if (!in_array($kind,['original','annotation'],true)) mini_fail(400,'图片类型无效');
    $image=safe_image_path(__DIR__,$row[$kind==='original'?'image_path':'annotation_path']??null);
    if (!$image || !is_file($image)) mini_fail(404,'图片不存在');
    $mime=(@getimagesize($image))['mime'] ?? '';
    if (!in_array($mime,['image/jpeg','image/png','image/webp'],true)) mini_fail(404,'图片格式无效');
    header('Content-Type: '.$mime);header('Content-Length: '.filesize($image));readfile($image);
} catch(Throwable $e) {
    error_log('mini_v1: '.$e->getMessage());
    mini_fail(500,'查询失败，请联系管理员');
}
