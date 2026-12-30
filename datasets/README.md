# 第一路线 4,426 张（部署包副本）

本目录是训练使用的数据集。图片只存一份，三套 YOLO 标签和 labelme 标注各自成目录。

| 集合 | 图片 | 原始场景哈希数 | 本轮保留的红黄源图 | 另导入的照片 |
| --- | ---: | ---: | ---: | ---: |
| train | 4101 | 1328 | 54 | 26 |
| val | 171 | 145 | 16 | 0 |
| test | 154 | 138 | 6 | 0 |

## 布局

| 路径 | 内容 |
| --- | --- |
| `images/{train,val,test}` | 全部 4,426 张图片，只此一份 |
| `colors/labels/{train,val,test}` · `colors/data.yaml` | 三色标签，`nc 3`：`red, green, yellow` |
| `four_class/labels/{train,val,test}` · `four_class/data.yaml` | 四类标签，`nc 4`：`needle, red, green, yellow` |
| `needle/labels/{train,val,test}` · `needle/data.yaml` | 单指针标签，`nc 1`：`needle` |
| `labelme/{train,val,test}` | labelme 标注 JSON，`imagePath` 指向 `../../images/<集合>/<文件名>.jpg` |
| `manifest.json` · `split.csv` · `verification.json` | 单图来源与标注哈希、三套数据共用的划分、核验记录 |

## 训练前

Ultralytics 按图片路径中的 `images` 替换为 `labels` 查找标签。本目录图片统一放在 `images/`，因此训练某一类标签前，先在该标签目录内建立名为 `images` 的目录链接或副本，再使用同目录的 `data.yaml`。

三套数据共用 `split.csv`，不要在三个标签目录独立随机划分。four_class 顺序为 needle、red、green、yellow；needle 仅指针；colors 依次为 red、green、yellow。请在副本中修改标注并重新同步。

## 其他
[weights]weights文件夹用于存放没有服务器中使用的权重文件。这些是训练中反馈较好的权重，可用于预训练、预标注和模型能力对比。

[数据核验](verification.json) 记录集合对齐、跨集合隔离和框坐标往返的结果。
