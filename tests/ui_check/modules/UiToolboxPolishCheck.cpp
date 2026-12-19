#include "Support.hpp"
#include <QGridLayout>
#include <QListView>
#include <QListWidget>
#include <QTextEdit>
int UiToolboxPolishCheck(QApplication &app) {

        const int fontId = QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath(QStringLiteral("Fonts/msyh.ttc")));
        const auto families = QFontDatabase::applicationFontFamilies(fontId);
        if (!families.isEmpty()) app.setFont(QFont(families.first(), 10));
        app.setStyle(Theme::createStyle());
        Theme::setSpec(Theme::defaultSpec());
        Theme::apply(app);
        int failures = 0;
        const auto expect = [&](bool ok, const char *text) {
            printf("%s %s\n", ok ? "PASS" : "FAIL", text);
            if (!ok) ++failures;
        };
        ToolboxPage page;
        // 工具页按需搭：刚构造只有目录页；第一次进才搭那一片，只发一次 toolBuilt，再进不重建。
        QList<ToolboxPage::Tool> built;
        QObject::connect(&page, &ToolboxPage::toolBuilt, &page, [&](ToolboxPage::Tool tool) { built << tool; });
        bool noneBuilt = page.inCatalog() && page.findChild<QWidget *>(QStringLiteral("toolboxCatalog")) != nullptr;
        for (const auto tool : ToolboxPage::tools())
            noneBuilt = noneBuilt && !page.hasTool(tool) && page.findChild<QWidget *>(ToolboxPage::toolPageName(tool)) == nullptr;
        expect(noneBuilt, "a fresh toolbox builds only the catalog, no tool page");
        page.showTool(ToolboxPage::Tool::Coord);
        QWidget *coordPage = page.findChild<QWidget *>(ToolboxPage::toolPageName(ToolboxPage::Tool::Coord));
        expect(coordPage != nullptr && page.hasTool(ToolboxPage::Tool::Coord) && !page.hasTool(ToolboxPage::Tool::Anvil)
                   && built == QList<ToolboxPage::Tool>{ToolboxPage::Tool::Coord},
               "first visit builds exactly that tool page");
        page.showCatalog();
        page.showTool(ToolboxPage::Tool::Coord);
        expect(built.size() == 1 && page.findChild<QWidget *>(ToolboxPage::toolPageName(ToolboxPage::Tool::Coord)) == coordPage,
               "revisiting a tool keeps the built page instead of rebuilding");
        for (const auto tool : {ToolboxPage::Tool::Beacon, ToolboxPage::Tool::Brewing, ToolboxPage::Tool::Trim, ToolboxPage::Tool::Server})
            page.showTool(tool);
        {
            auto *beaconFrom = page.findChild<QSpinBox *>(ToolboxPage::beaconFromSpinName());
            expect(beaconFrom != nullptr && beaconFrom->specialValueText() == QStringLiteral("无"),
                   "beacon current level 0 reads 无 (#407)");
            expect(page.findChild<QComboBox *>(QStringLiteral("toolboxBrewingVersion")) == nullptr
                       && page.findChild<QComboBox *>(QStringLiteral("toolboxTrimVersion")) == nullptr,
                   "brewing and trim panels no longer have target version combos");
            auto *potion = page.findChild<QComboBox *>(ToolboxPage::brewingPotionComboName());
            if (potion != nullptr) {
                page.setBrewingPotions({QStringLiteral("迅捷药水"), QStringLiteral("盘丝药水")});
                potion->resize(500, 36);
                QResizeEvent resizeEvent(potion->size(), QSize());
                QCoreApplication::sendEvent(potion, &resizeEvent);
                auto *view = qobject_cast<QListView *>(potion->view());
                const int cellWidth = view != nullptr ? view->gridSize().width() : 0;
                expect(view != nullptr && view->flow() == QListView::LeftToRight
                           && view->isWrapping() && cellWidth > 0
                           && cellWidth * 2 <= potion->width()
                           && cellWidth * 3 > potion->width(),
                       "brewing potion popup lays out two columns (#409)");
            } else {
                expect(false, "brewing potion combo exists");
            }
        }
        {
            ToolboxPage sample;
            sample.showTool(ToolboxPage::Tool::Text);
            QList<ToolboxPage::PaletteEntry> entries;
            for (int i = 0; i < 16; ++i)
                entries.append({QString::number(i, 16), QString::number(i), QStringLiteral("#4488cc"), true});
            sample.setTextPalette(entries);
            auto *textPalette = sample.findChild<QWidget *>(QStringLiteral("textPalette"));
            auto *layout = textPalette ? qobject_cast<QGridLayout *>(textPalette->layout()) : nullptr;
            auto *colors = layout && layout->itemAtPosition(0, 1)
                ? qobject_cast<QGridLayout *>(layout->itemAtPosition(0, 1)->layout()) : nullptr;
            bool exact = colors && colors->rowCount() == 2 && colors->columnCount() == 8;
            if (exact) {
                for (int i = 0; i < 16; ++i) {
                    auto *cell = colors->itemAtPosition(i / 8, i % 8);
                    exact &= cell && cell->widget() && cell->widget()->objectName()
                        == QStringLiteral("textCode_%1").arg(i, 1, 16);
                }
            }
            expect(exact, "text formatting palette is two rows of eight colors");
        }
        {
            ToolboxPage sample;
            sample.showTool(ToolboxPage::Tool::Banner);
            sample.setBannerPatterns({QStringLiteral("Cross"), QStringLiteral("Skull")});
            sample.setBannerColors({QStringLiteral("White"), QStringLiteral("Red")}, {Qt::white, Qt::red});
            sample.setBannerPatternAvailability({true, true}, {QString(), QStringLiteral("Skull item")});
            auto *gallery = sample.findChild<QListWidget *>(ToolboxPage::bannerPatternGridName());
            auto *palette = sample.findChild<QWidget *>(ToolboxPage::bannerPaletteName());
            auto *list = sample.findChild<QListWidget *>(ToolboxPage::bannerListName());
            auto *add = sample.findChild<QPushButton *>(ToolboxPage::bannerAddName());
            auto *up = sample.findChild<QPushButton *>(ToolboxPage::bannerUpName());
            auto *down = sample.findChild<QPushButton *>(ToolboxPage::bannerDownName());
            auto *copy = sample.findChild<QPushButton *>(QStringLiteral("toolboxBannerCopy"));
            auto *baseMode = sample.findChild<QPushButton *>(QStringLiteral("bannerBaseMode"));
            const auto swatches = palette ? palette->findChildren<QPushButton *>() : QList<QPushButton *>{};
            const bool ready = gallery && list && add && up && down && copy && baseMode && swatches.size() == 2;
            expect(ready, "banner gallery, palette, layer actions and command copy exist");
            if (ready) {
                expect(gallery->item(0)->toolTip() == QStringLiteral("Cross")
                           && gallery->item(1)->toolTip().contains(QStringLiteral("Skull item"))
                           && !gallery->item(1)->text().contains(QStringLiteral("Skull item")),
                       "only required banner pattern items appear in the tooltip");
                add->click();
                gallery->setCurrentRow(1);
                swatches.at(1)->click();
                expect(sample.bannerDraftLayer() == QStringLiteral("1:1") && sample.bannerLayers().size() == 1,
                       "a new banner draft does not change committed layers");
                add->click();
                list->setCurrentRow(1);
                up->click();
                expect(sample.bannerLayers() == QStringList{QStringLiteral("1:1"), QStringLiteral("0:0")}
                           && list->currentRow() == 0 && down->isEnabled(),
                       "moving a banner layer up preserves its selection");
                down->click();
                expect(sample.bannerLayers() == QStringList{QStringLiteral("0:0"), QStringLiteral("1:1")}
                           && list->currentRow() == 1,
                       "moving down restores the stacking order");
                baseMode->click();
                swatches.at(1)->click();
                expect(sample.bannerBaseColor() == 1 && sample.bannerLayers().size() == 2,
                       "the palette can set the base without changing existing layers");
                const QString command = QStringLiteral("/give @s minecraft:red_banner");
                sample.setBannerCommand(command);
                copy->click();
                expect(QGuiApplication::clipboard()->text() == command && copy->parentWidget() == up->parentWidget(),
                       "banner command copy remains in the preview and layers panel");
            }
        }

        const QStringList names{QStringLiteral("coordResult"), ToolboxPage::beaconResultName(),
                                ToolboxPage::brewingResultName(), ToolboxPage::trimResultName()};
        for (const auto &name : names) {
            auto *copy = page.findChild<QPushButton *>(name + QStringLiteral("Copy"));
            expect(copy != nullptr && !copy->isEnabled() && !copy->autoDefault(), "empty report cannot copy and does not steal Enter");
        }
        const QString report = QStringLiteral("材料清单\n铁锭 × 9\n保留原样 <测试> & 引号");
        page.setCoordinateRows({QStringLiteral("主世界 <位置>"), QStringLiteral("区块 -1, -2")});
        page.setBeaconResult(report); page.setBrewingResult(report); page.setTrimResult(report);
        for (const auto &name : names) {
            auto *copy = page.findChild<QPushButton *>(name + QStringLiteral("Copy"));
            if (copy == nullptr) { expect(false, "copy button exists"); continue; }
            expect(copy->isEnabled(), "nonempty report enables copy");
            copy->click();
            const auto expected = name == QStringLiteral("coordResult")
                ? QStringLiteral("主世界 <位置>\n区块 -1, -2") : report;
            expect(QGuiApplication::clipboard()->text() == expected, "copy preserves Unicode/newlines and never exposes HTML");
        }
        page.setCoordinateRows({}); page.setBeaconResult({}); page.setBrewingResult({}); page.setTrimResult({});
        for (const auto &name : names) {
            auto *copy = page.findChild<QPushButton *>(name + QStringLiteral("Copy"));
            expect(copy != nullptr && !copy->isEnabled(), "clearing report prevents copying stale results");
        }
        int requests = 0;
        QObject::connect(&page, &ToolboxPage::serverCheckRequested, &page, [&](const QString &) { ++requests; });
        auto *address = page.findChild<QLineEdit *>(QStringLiteral("serverAddress"));
        expect(address != nullptr, "server address input exists");
        if (address != nullptr) {
            page.setServerBusy(true);
            QMetaObject::invokeMethod(address, "returnPressed", Qt::DirectConnection);
            expect(requests == 0, "Enter cannot bypass busy server-check button");
            page.setServerBusy(false);
            QMetaObject::invokeMethod(address, "returnPressed", Qt::DirectConnection);
            expect(requests == 1, "Enter starts exactly one check when idle");
        }
        // 「在线」那一格：-1 是「服务器没说」，不是「0 个人」—— 不许把 -1 画上屏。
        expect(ToolboxPage::serverPlayerCountText(7, 20) == QStringLiteral("7 / 20"),
               "server player count renders shown/max");
        expect(ToolboxPage::serverPlayerCountText(7, -1) == QStringLiteral("7"),
               "server player count omits the missing maximum");
        expect(ToolboxPage::serverPlayerCountText(0, 0) == QStringLiteral("0"),
               "zero players reported stays 0 (not treated as unknown)");
        expect(ToolboxPage::serverPlayerCountText(-1, -1).isEmpty(),
               "server that reported no online count yields empty text, never -1");
        ToolboxPage::ServerView noCountsView;
        noCountsView.ok = true;
        noCountsView.address = QStringLiteral("example.test");
        noCountsView.motd = QStringLiteral("欢迎");
        noCountsView.version = QStringLiteral("Paper 1.21.4");
        noCountsView.players = ToolboxPage::serverPlayerCountText(-1, -1);
        noCountsView.latency = QStringLiteral("26 ms");
        page.setServerView(noCountsView);
        const auto *serverResult = page.findChild<QLabel *>(QStringLiteral("serverResult"));
        expect(serverResult != nullptr && serverResult->text().contains(QStringLiteral("Paper 1.21.4")) &&
                   !serverResult->text().contains(QStringLiteral("在线")),
               "server card omits the 在线 line when the count is unknown");
        noCountsView.players = ToolboxPage::serverPlayerCountText(7, 20);
        page.setServerView(noCountsView);
        expect(serverResult != nullptr && serverResult->text().contains(QStringLiteral("在线")),
               "server card shows the 在线 line when the count is known");
        auto *history = page.findChild<QListWidget *>(QStringLiteral("serverHistory"));
        expect(history != nullptr && history->count() == 1, "checking the same server updates one row");
        {
            noCountsView.address = QStringLiteral("mc.example.com");
            noCountsView.addressKey.clear();
            noCountsView.ok = true;
            noCountsView.timedOut = false;
            noCountsView.kind.clear();
            noCountsView.latencyMs = 42;
            noCountsView.latency = QStringLiteral("42 ms");
            page.setServerView(noCountsView);
            noCountsView.latencyMs = 51;
            noCountsView.latency = QStringLiteral("51 ms");
            page.setServerView(noCountsView);
            noCountsView.latencyMs = 38;
            noCountsView.latency = QStringLiteral("38 ms");
            page.setServerView(noCountsView);
            QString statsText;
            for (int row = 0; history && row < history->count(); ++row) {
                if (history->item(row)->data(Qt::UserRole).toString() ==
                    QStringLiteral("mc.example.com")) {
                    statsText = history->item(row)->text();
                    break;
                }
            }
            expect(statsText.contains(QStringLiteral("3 次 38–51 ms")),
                   "same address keeps this session's count and latency range");

            noCountsView.ok = false;
            noCountsView.timedOut = true;
            noCountsView.latencyMs = -1;
            noCountsView.latency.clear();
            page.setServerView(noCountsView);
            statsText.clear();
            for (int row = 0; history && row < history->count(); ++row) {
                if (history->item(row)->data(Qt::UserRole).toString() ==
                    QStringLiteral("mc.example.com")) {
                    statsText = history->item(row)->text();
                    break;
                }
            }
            expect(statsText.contains(QStringLiteral("超时 1 次")),
                   "timeout count is appended to the same row");
        }
        for (int index = 0; index < 21; ++index) {
            noCountsView.address = QStringLiteral("server-%1.test").arg(index);
            page.setServerView(noCountsView);
        }
        expect(history && history->count() == 20 && history->item(0)->text().startsWith(QStringLiteral("server-1.test")),
               "server history caps at 20 and removes the oldest address first");
        page.showCatalog();
        expect(history && history->count() == 0, "leaving the server tool clears history");
        page.showTool(ToolboxPage::Tool::Text);
        auto *editor = page.findChild<QTextEdit *>(QStringLiteral("textPreview"));
        auto *source = page.findChild<QPlainTextEdit *>(QStringLiteral("textSource"));
        expect(editor && source && !editor->isReadOnly() && !source->isReadOnly(),
               "both preview and source accept direct editing");
        ToolboxPage::TextRun run;
        run.text = QStringLiteral("彩色测试");
        run.color = QColor(Qt::red);
        run.colorCode = QStringLiteral("§c");
        run.bold = true;
        page.setTextPreviewRuns({run});
        const auto runs = page.textPreviewRuns();
        expect(runs.size() == 1 && runs.first().text == run.text && runs.first().bold &&
                   runs.first().colorCode == run.colorCode,
               "editing preview preserves the Minecraft color code and formatting");
        QImage preview(900, 750, QImage::Format_ARGB32_Premultiplied);
        preview.fill(Qt::white);
        QPainter painter(&preview); painter.setFont(app.font());
        const QList<QColor> inks{QColor("#075b50"), QColor("#185a9d"), QColor("#e4e9ed")};
        for (int column = 0; column < inks.size(); ++column) {
            const int x = column * 300;
            painter.fillRect(QRect(x, 0, 300, 750), column == 2 ? QColor("#20262c") : QColor("#f5f8f7"));
            painter.setPen(inks[column]);
            painter.drawText(QRect(x + 68, 20, 220, 28), Qt::AlignVCenter, QStringLiteral("工具箱 · 线稿预览"));
            const auto tools = ToolboxPage::tools();
            for (int index = 0; index < tools.size(); ++index) {
                const auto tool = tools[index]; const auto icon = ToolboxPage::toolIcon(tool, inks[column]);
                const auto image = icon.pixmap(24, 24).toImage();
                expect(!image.isNull() && image.hasAlphaChannel(), "tool icon renders with transparency");
                icon.paint(&painter, QRect(x + 26, 80 + index * 64, 24, 24));
                icon.paint(&painter, QRect(x + 70, 72 + index * 64, 40, 40));
                painter.drawText(QRect(x + 130, 78 + index * 64, 160, 28), Qt::AlignVCenter, ToolboxPage::toolName(tool));
            }
        }
        painter.end();
        const QString path = qEnvironmentVariable("WTFML_TOOLBOX_ICON_PREVIEW");
        if (!path.isEmpty()) expect(preview.save(path), "save icon preview sheet");
        return failures ? 1 : 0;
    
 return 0;
}


