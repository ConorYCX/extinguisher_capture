<?php

/* 设备上传入口：保存图片，并将记录以 status=0 放入异步识别队列。 */

header('Content-Type: application/json; charset=utf-8');
require_once __DIR__ . '/control_store.php';

$db_file = __DIR__ . '/database/audio_camera.db';
$base_dir = __DIR__;

// 获取POST数据
$client_id = trim($_POST['client_id'] ?? '');//获取设备上传的client_id
$time = trim($_POST['time'] ?? '');//获取设备上传的时间

//校验设备ID和上传文件，避免非法路径和无效上传进入存储目录
if (!preg_match('/^[A-Za-z0-9_-]{1,64}$/', $client_id) || $time === '' ||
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

/*使用设备上传的client_id创建一个文件夹*/
$path = $base_dir . '/audio_camera/' . $client_id;
if( is_dir($path) === false )
{
    mkdir($path,0755, true);
}

$time_safe = preg_replace('/[^A-Za-z0-9_-]/', '_', $time); //替换文件名中的特殊字符

// $imgname = $_FILES['files']['name'];
//上传的文件临时存储的位置
$tmp = $_FILES['files']['tmp_name'];
// $error = $_FILES['files']['error'];

//文件的名字为:$time.".jpg"  (上传的时间.jpg)
$relative_path = "audio_camera/".$client_id."/".$time_safe . '.jpg';
//把临时文件存储到 $path 文件夹($path 就是上面以设备的上传的client_id创建的文件夹)
$image_path = __DIR__ . "/" . $relative_path;
if (!move_uploaded_file($tmp, $image_path)) {
    http_response_code(500);
    echo json_encode(['code' => 'ERROR', 'message' => '图片保存失败']);
    exit;
}


// 图片落盘后在同一请求内创建队列记录；写库失败会删除该图片。
try {
    $conn = new PDO("sqlite:" . $db_file); 
    $conn->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION); 
    $conn->exec("PRAGMA busy_timeout=5000;");
    
    // 创建表 
    $conn->exec("CREATE TABLE IF NOT EXISTS device_data ( 
        id INTEGER PRIMARY KEY AUTOINCREMENT, 
        client_id TEXT NOT NULL, 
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

    //写入数据库失败时删除刚保存的图片，避免留下无记录文件
    $conn->beginTransaction();

    // 准备SQL语句
    $sql = "INSERT INTO device_data (client_id, upload_time, image_path, status) 
            VALUES (:client_id, :upload_time, :image_path, 0)";
    
    $stmt = $conn->prepare($sql);
    
    // 绑定参数
    $stmt->bindParam(':client_id', $client_id);
    $stmt->bindParam(':upload_time', $time);
    $stmt->bindParam(':image_path', $relative_path);
    
    // 执行插入
    $stmt->execute();
    $conn->commit();
    
    // 获取插入的ID
    $insert_id = $conn->lastInsertId();
    
} catch(PDOException $e) {
    if (isset($conn) && $conn->inTransaction()) {
        $conn->rollBack();
    }
    if (file_exists($image_path)) {
        unlink($image_path);
    }
    // 数据库错误记录到日志
    error_log("数据库错误: " . $e->getMessage());
    http_response_code(500);
    echo json_encode(['code' => 'ERROR', 'message' => '数据库写入失败']);
    exit;
}

$ret = array('code'=>'OK','imei'=>$client_id,'time'=>$time,'sleep_time_ok'=>60,'sleep_time_err'=>60);//组合成key-value形式的数组
    
try {
    // Older firmware still uploads; only capable firmware is offered a command.
    if ((string)($_POST['config_protocol'] ?? '') === '1') {
        $command=offer_device_command(control_db(),$client_id);
        if ($command !== null) $ret['device_config']=$command;
    }
} catch(Throwable $error) { error_log('配置下发失败，保留等待重试: '.$error->getMessage()); }
echo json_encode($ret,JSON_UNESCAPED_UNICODE|JSON_UNESCAPED_SLASHES);//把数组转为json格式

?>
