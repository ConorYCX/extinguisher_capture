<?php
/* Read-only loopback Worker poll. Site nginx may additionally restrict this endpoint. */
header('Content-Type: application/json; charset=utf-8');
require_once __DIR__.'/control_store.php';
$remote=$_SERVER['REMOTE_ADDR'] ?? '';
if (!in_array($remote,['127.0.0.1','::1'],true)) {http_response_code(403);echo json_encode(['code'=>'ERROR']);exit;}
try {$db=control_db();
    if ($_SERVER['REQUEST_METHOD']==='POST') {
        $payload=json_decode(file_get_contents('php://input'),true,16,JSON_THROW_ON_ERROR);
        if (($payload['action'] ?? '')!=='release' || !is_array($payload['leases'] ?? null) || count($payload['leases'])>100) throw new InvalidArgumentException('Invalid release request');
        $db->exec('BEGIN IMMEDIATE');$released=0;
        $query=$db->prepare('UPDATE device_data SET status=0,lease_token=NULL,leased_at=NULL WHERE id=? AND lease_token=? AND status=1');
        foreach($payload['leases'] as $lease) {
            if (!is_int($lease['id'] ?? null) || !preg_match('/^[a-f0-9]{64}$/D',(string)($lease['lease_token'] ?? ''))) throw new InvalidArgumentException('Invalid lease');
            $query->execute([$lease['id'],$lease['lease_token']]);$released+=$query->rowCount();
        }
        $db->exec('COMMIT');echo json_encode(['code'=>'OK','released'=>$released]);exit;
    }
    $state=control_state($db);control_heartbeat($db,$state['enabled']?'running':'paused');echo json_encode(['code'=>'OK','data'=>control_state($db)]);}
catch(Throwable $e) {if(isset($db)&&$db->inTransaction())$db->exec('ROLLBACK');http_response_code(500);echo json_encode(['code'=>'ERROR']);}
