# Caged Kingdom 消费端边界（历史本地项目）

本参考仅适用于单独维护的 Caged Kingdom（CK）仓库。原 JCE 示例骨架已退役。
当前示例见 `examples/README.md`。先定位用户指定的 CK 仓库，读取 README、
docs/COUNTRYSIDE_DEMO.md、docs/CONTINUE_HERE.md、适用 AGENTS 和资产条款。
上次记录的源码项目位于该仓库的
projects/countryside/CK_COUNTRYSIDE_INTEGRATED_v0.17/。

场景、玩法、数值、资产、UI、专用生成器和测试归属 CK；通用引擎、编辑器、存储
与构建机制归属 JCE，显式接收输入。应用作者使用公开 SDK 与受支持工具；缺失能力
提交为独立引擎需求，不让项目依赖私有实现。不修改第三方原始源码。

## 产品方向与事实来源

乡下按冻结 v1.1 纳入正史。主角临时借住湖谷旧屋，家人仍在 Home City，保留
HOME_RETURN 兼容标识。探索、日常生活、战斗、简洁剧情依次优先。Genshin-like
的原创或合法授权画面、30–60 分钟节奏与后续自由探索是最终目标，不代表当前版本
通过。源码或模型许可不能自动授予字体和其它资产权利。

当前场景数量、产物哈希、原始收据、失败尝试和缺口由指定 CK 仓库的续接记录维护。
本参考不再累积相互矛盾的历史批次，旧实测不能认证新产物。仅更新已审查路径的字节
清单，保留历史记录。

## 构建与实际验收

使用匹配的安装 SDK，复用同一兼容目标/variant 缓存。公开 app --asset-closure
不经 --cook-assets 即可选择并认证原始 native Release 资产；它不选择 GUI Dist，
不证明 stock 资产已最小化，也不认证运行画面。Bundle --single-file --target auto
是便携元数据，不是另一系统的运行证明。核对实际选中归档与跨目录运行，再分别验收
源码项目 Editor Play、普通平台程序、确切单文件 Bundle 重新打开。观测用 EXE 有
独立身份，不能替代产品入口。

每个入口保留输入、资源、Play/Stop 与正常退出证据。哈希、CPU mock 和打包成功
不代替原生验收。观察世界反馈和物品变化，包含拒绝与重复操作；解析明确的
interaction_result status/success/code，不能把意图、focus 或 visit 当成功。
请求的截图名称/时间不是已完成状态或实际提交帧；保留提交/完成事件，未知帧号如实
记为未知。异步读回与后续动作的隔离仅属于 QA 输入，不增加产品等待。

固定 callback dt、已接纳模拟时间与墙钟是不同的时钟。回放时长不是玩家时长或 FPS。
区分编辑器/运行时和不同后端的性能批次，证明相关资产驻留；稳态比较排除编译及
截图成本。

单可执行程序意味着必要载荷内嵌且不依赖旁侧文件；运行生成的配置应单独记录。
Release 为控制台+GUI，GUI-only Dist 必须使用匹配 SDK 与实际构建，不能重命名冒充。
生成物和原始证据放在指定仓库的 build 中。

## 状态与视觉所有权

一个纯 Session 负责进度、资源与时间，一个公开 API Director 负责输入、focus 和
调度，不恢复历史重复输入宿主。专用视觉 owner 只恢复自身修改且仍拥有的字段。
原生 Transform 是 C float，精确规范化自身写入身份，不能用宽 epsilon 吞掉真实
外部编辑；检查失败/部分写入和反复 start/Stop，并结合实际组件读回及画面。

Session export/restore 不是持久存档。Scene save_game 不会自动保存任意 Lua table，
signed32 统计也不是完整 JSON 存储。使用已验证的公开存储服务、版本/config 校验
和两个进程的写读证明；能力缺失提交通用 SDK 需求，不借场景文本或私有文件系统
绕过边界。
