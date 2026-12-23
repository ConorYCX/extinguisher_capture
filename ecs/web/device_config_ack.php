<?php
/* Device receipt: the random command token authorizes only that exact command. */
header('Content-Type: application/json; charset=utf-8');
require_once __DIR__ . '/control_store.php';
if ($_SERVER['REQUEST_METHOD']!=='POST') {http_response_code(405);echo json_encode(['code'=>'ERROR']);exit;}
try {
    $id=(string)($_POST['command_id'] ?? '');$client=(string)($_POST['client_id'] ?? '');$url=(string)($_POST['server_url'] ?? '');
    if (!acknowledge_device_command(control_db(),$id,$client,$url)) {http_response_code(409);echo json_encode(['code'=>'ERROR','message'=>'指令或设备回执不匹配']);exit;}
    echo json_encode(['code'=>'OK','command_id'=>$id,'message'=>'设备配置已确认'],JSON_UNESCAPED_UNICODE);
} catch(Throwable $e) {error_log('设备配置回执失败: '.$e->getMessage());http_response_code(500);echo json_encode(['code'=>'ERROR']);}
