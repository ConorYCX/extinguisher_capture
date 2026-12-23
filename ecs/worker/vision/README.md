# Portable gauge reader

默认 `GaugeReader()` 为第一路线：`color_zone.pt`绿框 + `needle_full.pt`全图指针检测 + 亮针脊线／Canny稳健拟合 + 有限针段对绿框判定。`GaugeReader(mode='route2')`改用绿框裁图和 `needle_crop.pt`分割。

部署时将 `vision/` 与 `weight/` 并排放在Worker目录，权重由 `configs/workflow.yaml`相对定位。默认CPU，指针门槛0.50、绿框0.45。没有表盘识别、霍夫圆、HSV或重心推算。阈值与几何边界集中在同一YAML。

外部兼容接口：

```python
from vision.recognize import recognize_gauge_from_file, recognize_gauge_from_url
result = recognize_gauge_from_file('photo.jpg', include_annotation=True)
```

返回 classification、confidence、reason、reason_text、needle_angle、green_bbox、measurement_details，以及可选annotation_jpeg_base64。角度是0～180°无向针轴；green_interval为null；历史兼容的readability字段仍存在但不在界面展示。置信度不是正确率，矩形只是绿区近似。

详细数据流和判定条件见上级 `WORKFLOW.md`；本地测试入口位于ECS目录外。
