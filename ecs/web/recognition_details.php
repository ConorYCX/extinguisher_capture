<?php
/* Shared result metadata validation and local JPEG storage. No request handler. */
const MAX_ANNOTATION_BYTES = 2097152;
const MAX_DETAILS_BYTES = 131072;

function optional_result_text($value, string $name, int $maximum): ?string
{
    if ($value === null || $value === '') return null;
    if (!is_string($value) || strlen($value) > $maximum || strpos($value, "\0") !== false) {
        throw new InvalidArgumentException($name . ' 无效或过长');
    }
    return trim($value);
}

function result_json($value, string $name, int $maximum = MAX_DETAILS_BYTES): ?string
{
    if ($value === null) return null;
    if (!is_array($value)) throw new InvalidArgumentException($name . ' 必须为 JSON 对象或数组');
    $encoded = json_encode($value, JSON_UNESCAPED_UNICODE | JSON_UNESCAPED_SLASHES | JSON_THROW_ON_ERROR, 32);
    if (strlen($encoded) > $maximum) throw new InvalidArgumentException($name . ' 过长');
    return $encoded;
}

function normalize_result_details(array $item): array
{
    $reasons = $item['reasons'] ?? null;
    if ($reasons !== null) {
        if (!is_array($reasons) || array_values($reasons) !== $reasons || count($reasons) > 32) {
            throw new InvalidArgumentException('reasons 必须为至多 32 个原因代码的数组');
        }
        foreach ($reasons as $reason) {
            if (!is_string($reason) || $reason === '' || strlen($reason) > 200) {
                throw new InvalidArgumentException('reasons 包含无效原因代码');
            }
        }
    }
    $encoded = $item['annotation_jpeg_base64'] ?? null;
    $bytes = null;
    if ($encoded !== null && $encoded !== '') {
        if (!is_string($encoded) || strlen($encoded) > 4 * (int)ceil(MAX_ANNOTATION_BYTES / 3)) {
            throw new InvalidArgumentException('结果图超过 2 MiB 限制');
        }
        $bytes = base64_decode($encoded, true);
        if ($bytes === false || strlen($bytes) > MAX_ANNOTATION_BYTES) {
            throw new InvalidArgumentException('结果图不是有效 base64');
        }
        $size = @getimagesizefromstring($bytes);
        if (!$size || $size[2] !== IMAGETYPE_JPEG || substr($bytes, 0, 2) !== "\xff\xd8"
                || $size[0] < 1 || $size[1] < 1 || $size[0] > 4096 || $size[1] > 4096
                || $size[0] * $size[1] > 12000000) {
            throw new InvalidArgumentException('结果图必须为有限尺寸的 JPEG');
        }
    }
    return [
        'reason_text' => optional_result_text($item['reason_text'] ?? null, 'reason_text', 4096),
        'reasons_json' => result_json($reasons, 'reasons', 8192),
        'measurement_details_json' => result_json($item['measurement_details'] ?? null, 'measurement_details'),
        'dial_background_json' => result_json($item['dial_background'] ?? null, 'dial_background', 8192),
        'annotation_bytes' => $bytes,
        'annotation_sha256' => $bytes !== null ? hash('sha256', $bytes) : null,
    ];
}

function annotation_relative_path(array $item): ?string
{
    if ($item['annotation_sha256'] === null) return null;
    // Both components are server-validated hashes, never a supplied filename.
    return 'audio_camera/results/' . $item['lease_token'] . '_' . $item['annotation_sha256'] . '.jpg';
}

function persist_result_annotation(string $base, array $item): array
{
    $relative = annotation_relative_path($item);
    if ($relative === null) return [null, false];
    $directory = $base . '/audio_camera/results';
    if (!is_dir($directory) && !mkdir($directory, 0755, true) && !is_dir($directory)) {
        throw new RuntimeException('结果图片目录创建失败');
    }
    $full = $base . '/' . $relative;
    if (is_file($full)) {
        if (!hash_equals($item['annotation_sha256'], hash_file('sha256', $full))) {
            throw new RuntimeException('已有结果图片校验失败');
        }
        return [$relative, false];
    }
    $temporary = tempnam($directory, '.result-');
    if ($temporary === false) throw new RuntimeException('结果图片临时文件创建失败');
    try {
        if (file_put_contents($temporary, $item['annotation_bytes'], LOCK_EX) !== strlen($item['annotation_bytes'])
                || !rename($temporary, $full)) {
            throw new RuntimeException('结果图片保存失败');
        }
        @chmod($full, 0644);
    } finally {
        if (is_file($temporary)) @unlink($temporary);
    }
    return [$relative, true];
}

function safe_local_image_url($path): ?string
{
    if (!is_string($path) || !preg_match('~^audio_camera/(?:[A-Za-z0-9_-]+/)*[A-Za-z0-9_-]+\.(?:jpe?g|png|webp)$~iD', $path)) {
        return null;
    }
    return '/' . $path;
}

function result_reason_text(array $row): string
{
    if (!empty($row['reason_text'])) return (string)$row['reason_text'];
    $code = (string)($row['reason'] ?? '');
    $translations = [
        'needle_in_green_box' => '针段位于YOLO绿框内',
        'needle_outside_green_box' => '针段位于YOLO绿框外',
        'needle_near_green_box_boundary' => '针段接近绿框边界',
        'needle_too_short_for_box_comparison' => '针段不足以判断位置',
        'crop_needle_not_found' => '绿区裁剪图未检出指针',
        'needle_mask_unusable' => '指针掩膜不可用',
        'crop_needle_not_inside' => '裁剪针段与绿框关系不明确',
        'green_roi_too_small' => '绿色框尺寸过小',
        'yolo_green_not_found' => '未检测到绿区',
        'green_band_geometry_unreliable' => '绿区色带拟合不可靠',
        'green_regions_ambiguous' => '存在多个独立绿区',
        'needle_too_short_for_zone_comparison' => '针段未可靠到达色带',
        'needle_in_green_zone' => '指针位于绿色范围内。',
        'needle_outside_green_zone' => '指针位于绿色范围外。',
        'needle_near_green_boundary' => '指针接近绿色边界，需要人工复核。',
        'green_zone_not_found_all_rules' => '所有颜色规则都未得到可靠绿色范围。',
        'yolo_gauge_not_found' => '未检测到满足置信度要求的表盘。',
        'recognition_error' => '识别程序出错，需要人工复核。',
    ];
    $texts = [];
    foreach (explode(',', $code) as $part) {
        if (isset($translations[$part])) $texts[] = $translations[$part];
    }
    return $texts ? implode(' ', $texts) : ($code !== '' ? '旧记录未保存中文原因，请查看原因代码。' : '尚未生成识别结果。');
}

function brief_result_reason(array $row): string
{
    $reason = (string)($row['reason'] ?? '');
    if (str_starts_with($reason, 'manual_override:')) return '人工确认异常';
    $translations = [
        'needle_in_green_box' => '针段位于YOLO绿框内',
        'needle_outside_green_box' => '针段位于YOLO绿框外',
        'needle_near_green_box_boundary' => '针段接近绿框边界',
        'needle_too_short_for_box_comparison' => '针段不足以判断位置',
        'crop_needle_not_found' => '绿区裁剪图未检出指针',
        'needle_mask_unusable' => '指针掩膜不可用',
        'crop_needle_not_inside' => '裁剪针段与绿框关系不明确',
        'green_roi_too_small' => '绿色框尺寸过小',
        'needle_outside_green_zone' => '指针在绿区外',
        'needle_near_green_boundary' => '指针接近绿区边界',
        'green_zone_not_found_all_rules' => '未识别到可靠绿区',
        'green_zone_not_found' => '未识别到绿区',
        'green_zone_weak' => '绿区覆盖不足',
        'green_zone_ambiguous' => '绿区候选不明确',
        'needle_yolo_not_found' => '未检测到指针',
        'needle_edges_missing' => '指针边缘不足',
        'needle_no_radial_line' => '指针直线拟合失败',
        'needle_line_weak' => '指针直线支持不足',
        'needle_fit_weak' => '指针拟合不可靠',
        'needle_not_linear' => '指针形状不符合直线',
        'needle_line_not_radial' => '指针方向偏离表盘中心',
        'needle_direction_ambiguous' => '指针朝向不明确',
        'needle_candidates_ambiguous' => '候选方向或位置冲突',
        'needle_ambiguous' => '指针识别不明确',
        'needle_invalid_angle' => '指针角度无效',
        'yolo_gauge_not_found' => '未检测到表盘',
        'yolo_roi_too_small' => '表盘图像过小',
        'image_decode_or_size_error' => '图像无效或尺寸过小',
        'image_read_error' => '图片读取失败',
        'image_decode_error' => '图片解码失败',
        'image_download_error' => '图片下载失败',
        'recognition_error' => '识别程序出错',
    ];
    $parts = [];
    foreach (explode(',', $reason) as $code) {
        if (isset($translations[$code])) $parts[] = $translations[$code];
    }
    return $parts ? implode('；', array_unique($parts)) : result_reason_text($row);
}

