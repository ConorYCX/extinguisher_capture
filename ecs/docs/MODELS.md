[← 项目首页](../README.md) · [判读规则](WORKFLOW.md)

# 选择与更换模型

默认识别入口为 `vision.paired.make_reader()`。它从 [selection.json](../worker/vision/configs/selection.json) 读取每一步要调用的模型。两个角色可以共用同一个权重，也可以各用一个。当前配置采用方案 C。

| 方案 | `green` 负责色区 | `needle` 负责指针 | 每张图首轮推理次数 |
| --- | --- | --- | ---: |
| A | 四类 | 同一个四类模型 | 1 |
| B | 四类 | 单指针 | 2 |
| C | 三色 | 单指针 | 2 |
| 混合 | 三色 | 四类 | 2 |

## 哪些权重可以用

- 两个角色都接收完整照片，模型任务必须是 Ultralytics `detect`。程序按类别名称取框，类别编号可以不同。
- 色区模型加载时必须有 `green`。要保留红黄冲突检查，还应有 `red` 和 `yellow`。指针模型必须有 `needle`。同一份四类模型可同时满足两边要求。
- 第二路线在绿区裁图上做指针分割，要求 `segment` 模型。该路线和旧模型只在本地训练项目中保留。
- 检测到的指针框还要经过针轴拟合与几何判断。替换模型后，即使类别兼容，也要重新检查漏针、色框重叠和边界复核。

## 示例：让一份四类权重承担两个角色

以下仅展示字段关系。保留原配置中的尺寸、阈值和保护选项（包括 `dual_fit: true`），将每一步的 `green` 与 `needle` 指向同一模型键。相同输入、尺寸和模型键共用一次推理。同一个文件登记成两个键会重复加载。

```json
{
  "models": {
    "all": {
      "path": "../../weight/all.pt",
      "sha256": "<文件的 SHA-256 小写十六进制值>"
    }
  },
  "steps": [
    { "green": "all", "needle": "all" }
  ]
}
```

## 发布前检查

1. 在本地源码副本的 `worker/weight/` 放入可信来源的权重。保留上一版完整发布包，当前目录只留本次配置引用的模型。
2. 用 `Get-FileHash -Algorithm SHA256` 或 `sha256sum` 计算每个文件的摘要。更新 [权重清单](../worker/weight/manifest.json) 与 [选择配置](../worker/vision/configs/selection.json) 的 `models`、`steps`、`policy` 和步骤名。路径相对 `selection.json` 解析。
3. 同步更新 [VERSION](../VERSION) 和选择配置中的 `version`。几何参数见 [workflow.yaml](../worker/vision/configs/workflow.yaml)。只有更改这份文件时才更新 `workflow_sha256`，旧版基础流程的模型路径不控制当前选型。
4. 从 `ecs/worker` 用下面的命令预加载，再用相同设备、日期的照片做新旧对照。分别统计待复核、疑似异常、红黄来源中判正常的数量。重点检查结论发生变化的图片。
5. 按[安装指南](DEPLOY.md)重新生成校验清单和完整包，验证通过后整体部署并重启 Worker。只覆盖同名文件会触发哈希错误，运行中的进程也不会自动重载权重。

```bash
python -B -c "from vision.paired import make_reader; r=make_reader(device='cpu'); r.warmup(); print(r.version, r.weights, r.needle_weights)"
python -B -m vision.cli /path/to/photo.jpg
```

| 错误 | 对应检查 |
| --- | --- |
| `Weight hash mismatch` | 模型实际摘要是否与 `models` 中一致 |
| `Unexpected model classes` | 是否为全图检测模型，类别名称是否与角色一致 |
| `Invalid step` | 每一步的模型键是否存在，阈值是否在 (0, 1] 内 |
| `Workflow configuration differs` | 还原与当前模型一起验证过的几何配置 |
