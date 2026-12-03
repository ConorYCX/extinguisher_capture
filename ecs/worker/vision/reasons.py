"""Stable machine codes and readable operator explanations."""
MESSAGES = {
    'needle_in_green_zone': '指针位于可靠绿区内，可自动判为正常',
    'needle_outside_green_zone': '指针位于绿区外，判为异常',
    'needle_near_green_boundary': '指针接近绿区边界，需要人工复核',
    'green_zone_not_found_all_rules': '全部 HSV 规则均未得到可靠绿区',
    'green_zone_not_found': '未检测到符合要求的绿色区域',
    'green_zone_weak': '绿区像素不足或覆盖率不足',
    'green_zone_ambiguous': '存在多个接近的绿区候选，无法确定',
    'green_zone_fragmented': '绿色候选过于零碎，疑似文字或反光',
    'green_zone_radial_inconsistent': '绿色候选缺少连续色带，疑似细线或外圈干扰',
    'green_zone_unreliable': '绿色区域不可靠',
    'needle_unreliable': '指针识别或拟合不可靠',
    'needle_yolo_not_found': 'YOLO 未检测到指针',
    'needle_edges_missing': '指针检测框内可用边缘不足',
    'needle_no_radial_line': '指针框内未拟合出符合径向约束的直线',
    'needle_line_weak': '指针直线长度或边缘支持不足',
    'needle_fit_weak': '指针拟合不可靠',
    'needle_not_linear': '指针边缘不符合直线形状',
    'needle_line_not_radial': '拟合直线偏离表盘中心方向',
    'needle_direction_ambiguous': '无法确定指针朝向',
    'needle_candidates_ambiguous': '存在方向冲突的指针候选',
    'needle_invalid_angle': '指针角度无效',
    'needle_invalid_bbox': '指针检测框无效',
    'needle_invalid_image': '指针输入图像无效',
    'yolo_gauge_not_found': '未检测到达到置信度门槛的表盘',
    'yolo_roi_too_small': '表盘检测框过小，无法可靠识别',
    'image_decode_or_size_error': '图像格式无效或尺寸过小',
    'image_read_error': '图片读取失败',
    'image_decode_error': '图片解码失败',
    'unsupported_image_url': '图片 URL 必须为 HTTP 或 HTTPS',
    'image_too_large': '图片超过下载大小限制',
    'image_download_error': '图片下载失败',
}


def explain(reasons):
    return '；'.join(MESSAGES.get(code, code) for code in dict.fromkeys(reasons))
