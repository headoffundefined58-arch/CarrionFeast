# CarrionFeast（腐肉盛宴）

Skyrim SE/AE 沉浸式击杀生态拓展 SKSE 插件。

## 概念

击杀后，尸体处会生成**可食用残骸**：碎肉块、头颅、断肢、整尸。附近的食肉与食腐野兽会痴迷地奔向残骸、进食，最后留下粪便。食草动物不碰肉，只啃食草与树叶。

设计目标是与以下三个模组形成沉浸式联动，但**不依赖它们的 C++ API**：

- **Maximum Carnage** — 碎肉/血腥特效（其碎肉是 EXPL/HAZD 特效，无实体）
- **Next-Gen Decapitations** — 动态头颅（运行时 severed-head actor，无对外 API）
- **VioLens** — 击杀动画框架

由于三者都不暴露稳定 C++ 接口，插件在击杀点**自行生成残骸实体**，外观由 `CarrionFeast.ini` 的 base FormID 指定——指向上述模组的物件即可得到完全匹配的视觉。

## 食性推理

| 食性 | 代表种族 | 进食对象 |
|---|---|---|
| 肉食 Carnivore | 狼、熊、剑齿虎、蜘蛛、查鲁斯、巨魔、龙、尸鬼、Falmer | 尸体、碎肉、头颅、肢体 |
| 食腐 Scavenger | Skeever、Hagraven、骷髅、僵尸 | 同上（不主动猎） |
| 杂食 Omnivore | 人形 NPC、野猪、Horker | 肉 + 植物 |
| 草食 Herbivore | 鹿、麋、羊、马、牛、猛犸 | 草、树叶 |
| 不进食 None | 机械、幽灵、龙祭司、元素生物 | 无 |

## 模块

- `DeathWatcher` — TESDeathEvent / TESHitEvent 监听，组装 KillInfo
- `DietTable` — 种族/关键词 → 食性分类，进食许可判定
- `CarrionManager` — 残骸生成、过期、粪便转换、存档
- `FeedingAnimator` — 逐帧驱动的轻量进食状态机（靠近→进食→消耗）
- `RemainsStore` — 两个模块间的线程安全共享存储
- `Settings` — INI 配置

## 构建

本机无法本地编译（缺 cmake/MSVC/SDK），由 GitHub Actions 在 `windows-latest` 上构建：

- CommonLibSSE-NG **v3.6.0**（固定 ref，避免 REL::ID 漂移）
- `x64-windows-static-md` triplet（单文件 DLL，静态链接 spdlog/fmt）
- AE 1.6.x（Address Library）

产物发布到 `carrionfeast-latest` Release。

## 安装

1. 依赖：SKSE64、Address Library for SKSE Plugins
2. 把 `CarrionFeast.dll` / `.pdb` / `.ini` 放入 `Data/SKSE/Plugins/`
3. 用 xEdit 查证残骸 base object 的 FormID，填入 `CarrionFeast.ini` 的 `[BaseObjects]`
4. 在 MO2 中启用

## 配置

所有参数在 `config/CarrionFeast.ini`：残骸开关、生成概率、察觉半径、进食时长、粪便寿命、动画事件名等。默认不绑定任何 base object（`u*Form=0`），必须配置后才会生成可见残骸。
