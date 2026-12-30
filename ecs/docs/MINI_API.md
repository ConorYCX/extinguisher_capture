[← 项目首页](../README.md) · [人工确认流程](WORKFLOW.md)

# 微信小程序展示与复核接口 v1

小程序调用自有业务后端或云函数，后端验证微信登录态和本系统操作员权限后，再请求 ECS 的 /mini_v1.php。此接口服务于获准查看全站设备的操作员。不要直接把服务器密钥交给小程序或写入前端包。设备上传、控制指令、Worker 和旧版管理页仍使用原入口。

## 快速验证

在获准访问站点的业务后端设置环境变量后，用只读令牌检查统计接口。请勿在前端运行或将密钥写入日志。

```bash
curl -fsS -H "Authorization: Bearer $FIRECODE_MINI_READ_TOKEN" \
  "$SITE_URL/mini_v1.php?action=summary&client_id=407-A&upload_date=2026-12-27"
```

## 服务端接入

- PHP-FPM 站点进程读取 FIRECODE_MINI_READ_TOKEN 和可选的 FIRECODE_MINI_REVIEW_TOKEN。使用各自独立的随机值，建议各 32 个随机字节编码成 64 位十六进制字符串。密钥只存在密钥管理系统或非 Web 目录的服务配置内。不开通写权限时留空第二项。配置后重载站点的 PHP 进程。无可用配置时接口返回 503。
- 后端通过 HTTPS 连接站点，发送 Authorization 请求头，值为 Bearer、一个空格和相应密钥。反向代理需将 Authorization 传给 PHP。可在该站点现有 PHP FastCGI 配置中加入 fastcgi_param HTTP_AUTHORIZATION $http_authorization; 并限制入口只允许业务后端访问。
- 后端必须从可信会话获取身份和角色，再按操作选择密钥。建议记录复核操作员、时间、来源视图、原记录编号和返回码。名单授权、登录态、频率限制及审计由业务后端负责。不要向客户端提供任意转发地址、令牌或通用数据库访问功能。
- 旧管理页、设备指令接口、数据库和历史图片路径需由站点另行限制访问。新接口密钥不会改变原入口的访问策略。请把 view_data2.php 放在管理网络或已鉴权的反向代理之后。Worker 写回与取任务入口限制在 Worker 网络内。保留设备上传和回执入口。
- 安装包先执行迁移。调试使用 tests/verify_mini.py，在临时 SQLite 和本机 PHP 服务上检查，不连接生产数据。

## 请求和响应

除 image 成功返回图片字节外，统一 UTF-8 JSON。成功时 code 为 OK，失败时为 ERROR，另有 message 和 data。常见 HTTP 错误为 400 参数无效、401 密钥无效、403 权限不足、404 记录或图像已失效、405 方法错误、409 已复核或复核事务失败、415 请求格式不符、503 未启用。复核出现超时或 409 时重新查询队列，避免自动重复提交。

| 方法 | action | 参数和结果 |
|---|---|---|
| GET | summary | 可选 client_id、upload_date。返回 pending、review、normal、abnormal、unconfirmed 数量。unconfirmed 是 abnormal 的子集。跨库概览为分库读取，刷新时可能有瞬时差异。 |
| GET | devices | 可加上传日期和分页，items 是去重设备号字符串数组。 |
| GET | list | view 默认 abnormal，可选 unconfirmed=1、设备号、日期、分页。返回 items、total、page、limit。按上报时间倒序，再按库内 id 倒序。 |
| GET | detail | 传 view 与 id，返回单条记录，含 imei、iccid、model_version、needle_angle、readability 和 reason。旧设备的标识可能为空。 |
| GET | image | 传 view、id 和 kind，original 为原图，annotation 为标注图。业务后端转发字节或受控临时地址。禁止传入路径。 |
| POST | review | 仅复核密钥可用。Content-Type 为 application/json，传入来源 view、整数 id 和 decision。 |

单条详情（`detail`）另含 `upload_endpoint` 和 `firmware_version`，值为字符串或 null。列表保持原有结构。

view 可为 pending（待处理或检测中）、review（需人工判读）、normal、abnormal。unconfirmed=1 仅用于异常视图。page 从 1 开始，limit 默认 20，最大 100。upload_date 使用上报时间的 YYYY-MM-DD 日期，支持旧时间中的下划线。设备号和日期可以同时过滤。记录以 view 和 id 联合定位，各库 id 可能相同，转库后重新获取 id。original_id 用于关联原上传记录。

列表返回 id、original_id、view、client_id、upload_time、machine_classification、human_decision、reviewed_at、needs_review、confidence、reason_text、has_photo、has_annotation。confidence 是自动判读时有效针框与绿区框检测得分的较小值，不能视为状态正确概率。复核或未处理时可能为零或空。机器判异常且 human_decision 为空时显示“疑似异常，待确认”。异常确认后留库，否决后移入正常库，机器原结论保留。待复核图由操作员决定进入正常或异常库。

## 请求示例

```http
GET /mini_v1.php?action=list&view=abnormal&unconfirmed=1&client_id=407-A&upload_date=2026-12-27&page=1&limit=20
GET /mini_v1.php?action=detail&view=abnormal&id=17
GET /mini_v1.php?action=image&view=abnormal&id=17&kind=annotation
POST /mini_v1.php?action=review
Content-Type: application/json

{"view":"abnormal","id":17,"decision":"normal"}
```

复核支持 review 和 abnormal 两种来源。decision 只能为 normal 或 abnormal。小程序界面提交前再次显示设备号、拍摄时间和结论，成功后刷新列表与统计。未开放删除、下发配置和启停识别权限。

本机联调脚本位于训练项目的 tests 目录。微信应用注册、实际后端域名、登录绑定、操作员名单和密钥需由部署环境配置。
