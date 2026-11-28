// FA. 安装 Fabric 时一并装 Fabric API（#167）：方案第 7.2 节用例 1–4（纯函数 + 读盘那一个）。
//
// 夹具 meta/modrinth-versions-fabric-api-1.21.4.json 是一次真回复（1.21.4 + fabric）裁成的 8 条，
// 新的在前：0.119.4、0.119.3、0.119.2、0.119.0、0.118.5、0.118.0 是正式版，0.117.0 是 beta，
// 0.116.1 是正式版。
#include "Support.hpp"
#include "download/FabricApi.hpp"
#include "fakejar.hpp"

void runFabricApiTests() {
    section("FA. Fabric API（#167）：默认版 / 显示版本号 / 转附带文件 / 已有检测");

    const QString metaDir = QStringLiteral(REPO_ROOT_PATH) + "/tests/meta";
    QFile fixture(metaDir + "/modrinth-versions-fabric-api-1.21.4.json");
    const bool haveFixture = fixture.open(QIODevice::ReadOnly);
    check(haveFixture, "FA 读到了 Fabric API 版本列表夹具");
    if (!haveFixture) return;
    const QList<ResourceCatalog::VersionEntry> versions = ResourceCatalog::parseVersions(fixture.readAll());
    check(versions.size() == 8 && versions.first().versionNumber == QStringLiteral("0.119.4+1.21.4"),
          "FA 夹具解析出 8 条，新的在前", QString::number(versions.size()));
    if (versions.size() != 8) return;

    // --- 用例 1：默认选哪一版 ---------------------------------------------------
    check(FabricApi::defaultVersionIndex(versions) == 0, "FA1 夹具列表 → 选最新正式版（第 0 条 0.119.4）");
    {
        // 新的在前插两条 beta：仍然跳过它们选最新正式版。
        QList<ResourceCatalog::VersionEntry> withBeta = versions;
        ResourceCatalog::VersionEntry beta = versions.at(6);
        withBeta.prepend(beta);
        withBeta.prepend(beta);
        check(FabricApi::defaultVersionIndex(withBeta) == 2, "FA1 最前面是 beta 时跳过，选最新正式版",
              QString::number(FabricApi::defaultVersionIndex(withBeta)));
        QList<ResourceCatalog::VersionEntry> betaOnly{beta, beta};
        betaOnly[1].versionType = QStringLiteral("alpha");
        check(FabricApi::defaultVersionIndex(betaOnly) == 0, "FA1 全是测试版 → 选最新一条");
        check(FabricApi::defaultVersionIndex({}) == -1, "FA1 空表 → 无（-1）");
    }

    // --- 用例 2：显示版本号 -----------------------------------------------------
    check(FabricApi::displayVersion(QStringLiteral("0.119.4+1.21.4")) == QStringLiteral("0.119.4"),
          "FA2 「0.119.4+1.21.4」显示为「0.119.4」");
    check(FabricApi::displayVersion(QStringLiteral("0.119.4")) == QStringLiteral("0.119.4"),
          "FA2 没有「+」的原样返回");

    // --- 用例 3：版本条目 → 附带文件 ---------------------------------------------
    const QString versionDir = QStringLiteral("C:/sandbox/versions/fa-check");
    {
        VersionManager::ResourceFile file;
        QString problem;
        const bool ok = FabricApi::toInstanceFile(versions.first(), versionDir, &file, &problem);
        check(ok && problem.isEmpty(), "FA3 夹具第一条能转成附带文件", problem);
        check(file.dir == QDir::cleanPath(versionDir + QStringLiteral("/mods")),
              "FA3 落点 dir = <versionDir>/mods", file.dir);
        check(file.filename == QStringLiteral("fabric-api-0.119.4+1.21.4.jar") &&
                  file.sha1 == QStringLiteral("1c7871b6af04edc8b8f0dbad12606d67f6118a11") && file.size == 2149128 &&
                  file.url.startsWith(QStringLiteral("https://cdn.modrinth.com/data/P7dR8mSH/")),
              "FA3 文件名、sha1、大小、地址照主文件抄", file.filename + QLatin1Char(' ') + file.url);
        check(file.title == FabricApi::title(), "FA3 附带文件名称是「Fabric API」（失败文案用它）", file.title);
    }
    const auto rejected = [&](const QString &label, const std::function<void(ResourceCatalog::FileEntry &)> &spoil) {
        ResourceCatalog::VersionEntry entry = versions.first();
        for (ResourceCatalog::FileEntry &f : entry.files) spoil(f);
        VersionManager::ResourceFile file;
        QString problem;
        const bool ok = FabricApi::toInstanceFile(entry, versionDir, &file, &problem);
        check(!ok && !problem.isEmpty(), label, problem);
    };
    rejected(QStringLiteral("FA3 文件名含「/」→ 拒绝"),
             [](ResourceCatalog::FileEntry &f) { f.filename = QStringLiteral("sub/fabric-api.jar"); });
    rejected(QStringLiteral("FA3 文件名含「\\」→ 拒绝"),
             [](ResourceCatalog::FileEntry &f) { f.filename = QStringLiteral("sub\\fabric-api.jar"); });
    rejected(QStringLiteral("FA3 文件名是「..」→ 拒绝"),
             [](ResourceCatalog::FileEntry &f) { f.filename = QStringLiteral(".."); });
    rejected(QStringLiteral("FA3 sha1 不是 40 位十六进制 → 拒绝"),
             [](ResourceCatalog::FileEntry &f) { f.sha1 = QStringLiteral("1c7871b6af04edc8"); });
    rejected(QStringLiteral("FA3 sha1 为空 → 拒绝"), [](ResourceCatalog::FileEntry &f) { f.sha1.clear(); });
    rejected(QStringLiteral("FA3 下载地址不是 http(s) → 拒绝"),
             [](ResourceCatalog::FileEntry &f) { f.url = QStringLiteral("file:///C:/fabric-api.jar"); });
    {
        ResourceCatalog::VersionEntry entry = versions.first();
        entry.files.clear();
        VersionManager::ResourceFile file;
        QString problem;
        check(!FabricApi::toInstanceFile(entry, versionDir, &file, &problem) && !problem.isEmpty(),
              "FA3 没有可下载的文件 → 拒绝", problem);
    }

    // --- 用例 4：实例里是不是已经有 Fabric API ------------------------------------
    {
        QTemporaryDir temp;
        check(temp.isValid(), "FA4 临时目录可建");
        if (!temp.isValid()) return;
        const QString mods = temp.filePath(QStringLiteral("mods"));
        QDir().mkpath(mods);
        check(!FabricApi::installedIn(mods), "FA4 空的 mods 目录 → 没有");
        check(!FabricApi::installedIn(temp.filePath(QStringLiteral("missing"))), "FA4 mods 目录不存在 → 没有");
        const QByteArray apiJson = QByteArrayLiteral(R"({"schemaVersion":1,"id":"fabric-api","version":"0.119.4+1.21.4"})");
        const QByteArray otherJson = QByteArrayLiteral(R"({"schemaVersion":1,"id":"sodium","version":"0.6.0"})");
        const bool madeOther = makeFakeJar(mods + QStringLiteral("/sodium-fabric-0.6.0.jar"),
                                           {{QStringLiteral("fabric.mod.json"), otherJson}});
        check(madeOther, "FA4 造出别的模组的假 jar");
        check(!FabricApi::installedIn(mods), "FA4 只有别的模组 → 不误判为已有");
        const bool madeRenamed = makeFakeJar(mods + QStringLiteral("/renamed-library.jar"),
                                             {{QStringLiteral("fabric.mod.json"), apiJson}});
        check(madeRenamed && FabricApi::installedIn(mods), "FA4 改过名的 Fabric API jar（文件名不命中）靠读 fabric.mod.json 认出来");
        QFile::remove(mods + QStringLiteral("/renamed-library.jar"));
        check(!FabricApi::installedIn(mods), "FA4 删掉之后又判为没有");
        // 文件名快判：标准文件名的那份内容根本不是 zip，也判为已有 ⇒ 走的是文件名，没去读 jar。
        const QString notZip = mods + QStringLiteral("/fabric-api-0.119.4+1.21.4.jar");
        writeFileAt(notZip, QByteArrayLiteral("not a zip"));
        check(FabricApi::installedIn(mods), "FA4 标准文件名（内容不是合法 zip）→ 按文件名判为已有");
        QFile::remove(notZip);
        const QString upper = mods + QStringLiteral("/Fabric-API-0.119.4.JAR");
        writeFileAt(upper, QByteArrayLiteral("not a zip"));
        check(FabricApi::installedIn(mods), "FA4 文件名大小写不同也算");
        QFile::remove(upper);
        check(!FabricApi::installedIn(mods), "FA4 快判那两份删掉后又判为没有（只剩别的模组）");
        const bool madeDisabled = makeFakeJar(mods + QStringLiteral("/fabric-api-0.119.4+1.21.4.jar.disabled"),
                                              {{QStringLiteral("fabric.mod.json"), apiJson}});
        check(madeDisabled && FabricApi::installedIn(mods), "FA4 停用的（.jar.disabled）也算已有");
    }
}
