# 灭火器拍照采集与识别系统

本仓库包含设备固件、服务器部署文件和外壳结构文件，用于定时拍摄灭火器压力表，通过 4G 上传照片，再由服务器异步识别表盘与指针、展示识别结果。

## 目录结构

```text
.
├── audio_camera/             # ESP32-S3 摄像头设备固件
│   ├── main/                # 拍照、补光、4G 通信、授时、上传及休眠逻辑
│   ├── components/          # 摄像头、模组及 ESP-IDF 相关组件
│   ├── tests/               # 授时等功能的诊断检查
│   ├── sdkconfig            # 当前固件构建配置
│   ├── sdkconfig.defaults   # 默认配置
│   ├── build_upload.ps1     # Windows 编译脚本
│   └── flash_firmware.ps1   # 按构建生成的参数烧录固件
├── ecs/                     # 云服务器部署文件
│   ├── web/                 # 图片接收、任务队列、结果回写和查看页面
│   ├── worker/              # 常驻识别 Worker
│   │   ├── php/detect.py    # 领取任务、调用识别、提交结果
│   │   ├── vision/          # 表盘与指针识别、配置和可视化
│   │   └── weight/          # 色区及指针模型权重
│   ├── scripts/             # 部署前检查与安装脚本
│   ├── systemd/             # Worker 服务配置
│   ├── nginx/               # Nginx 配置示例
│   ├── manifest.sha256      # 部署文件完整性校验清单
│   └── README.md            # 服务器安装与升级说明
├── stl/                     # 设备外壳结构文件
│   ├── 盒子.STL             # 盒体打印模型
│   ├── 盖子.STL             # 盖体打印模型
│   ├── 盒子3.0.SLDPRT       # SolidWorks 盒体源文件
│   ├── 盖子3.0.SLDPRT       # SolidWorks 盖体源文件
│   ├── midCamMini3D图.step  # 开发板三维模型
│   ├── midCamMini原理图.pdf # 开发板原理图
│   └── 开发板图片.png       # 开发板外观
└── readme.md
```

## 各文件夹的用途

### audio_camera：设备端

面向 ESP32-S3 摄像头设备，负责拍照、按光照调整补光与曝光、通过 4G 上传图片，并在任务结束后休眠及定时唤醒。包含运营商时间获取、HTTP 备用授时和网络恢复逻辑；未取得有效真实时间时停止上传。

在已配置 ESP-IDF 4.4.7 的 Windows 环境中，进入该文件夹后执行：

```powershell
./build_upload.ps1
./flash_firmware.ps1 -Port COM3
```

脚本中的工具链路径与串口应根据本机环境调整。设备 ID、服务器地址和其他参数请结合当前源码及配置确认；固件默认仅用 4G，详见[固件说明](audio_camera/README.md)。构建缓存不随仓库上传，需要在本机重新编译。

### ecs：服务器端

接收设备图片并写入 SQLite 待处理队列，由 Python Worker 调用表盘、指针模型完成识别和结果回写，通过 PHP 页面展示原图、标注图、识别状态及详情。

包含 PHP 接口、Python 识别模块与模型权重、安装检查脚本、systemd 服务和 Nginx 示例配置。安装、升级、依赖与文件校验方式见 [ECS 部署说明](ecs/README.md)，识别模块说明见 [vision 文档](ecs/worker/vision/README.md)。

### stl：结构与打印

保存外壳盒体和盖体的 STL 打印文件及 SolidWorks 源文件。打印前应核对实际摄像头、主板、接口和安装尺寸；需要修改结构时使用 SLDPRT 源文件。

## 工作流程

1. 设备唤醒并启动摄像头、4G 模组。
2. 设备拍摄图片、取得真实时间并上传。
3. 服务器保存图片并加入识别队列。
4. Worker 识别表盘与指针，提交识别结果和标注图。
5. 页面展示结果；设备按服务器返回的间隔休眠，定时唤醒后重复采集。

上传接口返回成功表示图片接收及入队成功，识别结果由后续异步任务生成。
