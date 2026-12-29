VertexClothBake：在衣服顶点上做布料模拟，再反算成衣服骨骼动画，并生成一件带新权重的衣服副本（原衣服不变，动画要配副本用）。仅编辑器使用，不依赖其他项目插件。
- Source：资产面板、导出、写回动画
- Tools：后台 Python 计算，改这里不用重新编译插件
- Python 环境和任务文件夹的位置：编辑器偏好设置 > 插件 > 布料顶点烘焙

## 安装
1. 把整个仓库放到 UE 项目的 `Plugins/VertexClothBake`，编译编辑器（在 UE 4.26、Win64 上做的）。
2. 仓库里不带 Python 环境。要自己准备 Python 3.13，装 `newton 1.9.0`、`warp-lang 1.20.1`、`numpy 2.5.5`；计算需要 NVIDIA 显卡。
3. 在“编辑器偏好设置 > 插件 > 布料顶点烘焙”里填上 python.exe 和任务文件夹的位置。
