# Java 管理与启动参数

给维护 Java 运行时扫描、下载和启动 JVM 参数的人看。这里写现行行为与边界。

## Java 发现

设置页「游戏 → 运行时 → Java 版本」是全局 Java 的选择入口：下拉框列出「自动选择」、扫描到的各主版本，以及末尾的「Java 管理…」；选中主版本写入全局手动路径，选中自动恢复自动档后仍保留上次选中的路径缓存。管理页负责查看同一主版本的多条路径、下载、登记和移除。

「Java 管理」页与启动前的自动选择共用 `GlobalJavaSettings::scanLocalJavaVersions()`：

- 先扫启动器目录的 `WTFML/java/<主版本>`；旧版留在默认/当前游戏目录 `java/` 下的运行时也会补扫，已找到的主版本不覆盖；原版启动器的 `runtime/<组件>` 同样复用。
- 接着扫额外扫描目录、常见安装位置、`JAVA_HOME` / `JDK_HOME` 和 `PATH`。常见安装位置包括
  `ProgramFiles`、`ProgramFiles(x86)`、`ProgramW6432`、`LocalAppData/Programs`、用户目录下的
  `.jdks` / `.gradle/jdks` / `.sdkman/candidates/java`，以及各磁盘根目录下名字含 Java/JDK/GraalVM/Zulu 等关键词的顶层目录。
- 递归收集有深度、目录数、候选数和耗时上限（`javaExecutablesInRoots()`），单个目录被挂住或树太大时会提前收手。
- 页面底部「添加扫描目录…」把用户选的目录存入 `Java/ScanDirs`，重新扫描时递归扫它；
  「清除扫描目录」清空这份列表。扫描不写系统环境，也不改这些目录里的文件。

## 运行时下载

「Java 管理」页的「下载来源」下拉框决定逐行下载和「下载所有缺少的 Java」使用哪一家：

- Temurin（Adoptium）：默认来源，沿用原有的 TUNA 镜像、Adoptium API 与 Microsoft OpenJDK 兜底。
- Azul Zulu：查 Azul Metadata API 的最新稳定 Windows x64 JDK 包。
- GraalVM CE：查 `graalvm-ce-builds` 的 GitHub release 资产；API 不可用时退回已知版本直链。
- Oracle GraalVM（EE）：取 Oracle 官方 `download.oracle.com/graalvm/<主版本>/latest/` 归档。

运行时统一装到 `<启动器目录>/WTFML/java/<主版本>`，先解压到同目录下的临时暂存目录、核过主版本后再替换旧目录；
下载、解压失败或取消都不会留下半套运行时。整包在解压前核对官方 SHA-256（Temurin 元数据、Microsoft
`.sha256sum.txt`、Oracle/GraalVM `.sha256`、Azul API 等），压缩包经 `ZipUtil::extractArchives` 的受限
解压路径处理；没有可信校验和或校验不通过的包不安装，也不执行其中任何二进制。GraalVM 两档只提供
17 / 21 / 25，其他主版本的下载钮会置灰，批量下载也跳过它们。下载来源选择存在 `Java/DownloadSource`。

## 垃圾回收器与 JVM 参数

设置 → 游戏 → 高级 → JVM 参数里有两级：

- 「垃圾回收器」存 `Java/GcMode`，可选 G1GC（默认）、ZGC、ShenandoahGC、ParallelGC、SerialGC 和由 JVM 决定。
  `LauncherManager::generateJvmArguments()` 在 `-Xms` / `-Xmx` 之后、额外参数之前写入对应选项；
  ZGC 需要 Java 15 及以上、ShenandoahGC 需要 Java 17 及以上，明确给了更低主版本时跳过该选项。
- 「全局额外参数」存 `Java/ExtraArgs`，默认空，失焦或 Ctrl+Enter 保存。它排在回收器参数之后，
  实例的追加参数 `wtfml.meta.jvmArgs` 再排在最后，后写的选项覆盖前面的。

读取旧配置时没有 `Java/GcMode` 键，会把 `Java/ExtraArgs` 里的 GC 选择挪进档位并清掉那一条，
默认的 `-XX:+UseG1GC` 由此继续生效。

限制：Oracle GraalVM（EE）与 GraalVM CE 的下载受第三方服务可达性影响，无法访问时页面只记失败并保留现有运行时；
Zulu 与 GraalVM 的实际版本以各自接口当日返回为准。
