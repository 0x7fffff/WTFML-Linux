// 实例设置文件页的行是**代理画的**（步骤 139）：一页 60 条不该冒出 60 套行控件，
// 点行尾那颗开关要真把盘上的文件改名，刷新只换模型数据、视图和滚动位置都不动。
#include "Support.hpp"
#include "UiInstanceFilesTestHelpers.hpp"

#include "Popups.hpp"

#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QToolButton>

int UiFilesRowsCheck(QApplication &app) {
    app.setStyle(Theme::createStyle());
    Theme::setSpec(Theme::defaultSpec());
    Theme::apply(app);
    int failures = 0;
    const auto expect = [&failures](bool ok, const char *message, const QString &detail = QString()) {
        printf("%s %s%s\n", ok ? "PASS" : "FAIL", message,
               detail.isEmpty() ? "" : qPrintable(QStringLiteral("  [") + detail + QLatin1Char(']')));
        if (!ok) ++failures;
    };

    QTemporaryDir scratch(QDir::current().filePath(QStringLiteral(".files-rows-XXXXXX")));
    if (!scratch.isValid()) return 1;
    const QString mods = scratch.path() + QStringLiteral("/mods");
    QDir().mkpath(mods);

    InstanceFilesPage page;
    page.setCanToggle(true);
    page.setCanDelete(true);
    page.resize(900, 620);
    page.setDirectory(mods);
    page.refresh();
    page.show();
    app.processEvents();
    const int emptyChildren = static_cast<int>(page.findChildren<QWidget *>().size());

    for (int i = 0; i < 60; ++i) {
        uiMkFile(mods + QStringLiteral("/mod-%1.jar").arg(i, 2, 10, QLatin1Char('0')));
    }
    QListWidget *list = page.list();
    QWidget *viewport = list->viewport();
    page.refresh();
    app.processEvents();

    // ---- 守卫 1：60 行不建 60 套控件 ----
    const int fullChildren = static_cast<int>(page.findChildren<QWidget *>().size());
    expect(list->count() == 60, "fixture lists 60 mods", QString::number(list->count()));
    expect(fullChildren - emptyChildren < 10 && viewport->findChildren<QWidget *>().size() < 10,
           "60 rows add no per-row child widgets (rows are painted by the delegate)",
           QStringLiteral("空页 %1 / 60 行 %2 / 视口 %3")
               .arg(emptyChildren)
               .arg(fullChildren)
               .arg(viewport->findChildren<QWidget *>().size()));

    // ---- 守卫 2：点开关 ⇒ 盘上真改名，那一行跟着翻 ----
    // 产品里 toggleRequested 由控制器改名再刷新；这里照同一个约定接一份最小的改名。
    QObject::connect(&page, &InstanceFilesPage::toggleRequested, &page, [&page](const QString &path) {
        const QString target = path.endsWith(QStringLiteral(".disabled"))
                                   ? path.chopped(int(sizeof(".disabled") - 1))
                                   : path + QStringLiteral(".disabled");
        QFile::rename(path, target);
        page.refresh();
    });
    const auto rowOf = [&page, list](const QString &fileName) {
        for (int row = 0; row < list->count(); ++row) {
            if (QFileInfo(uiItemPath(&page, row)).fileName() == fileName) return row;
        }
        return -1;
    };
    const QString jar = mods + QStringLiteral("/mod-30.jar");
    int row = rowOf(QStringLiteral("mod-30.jar"));
    const auto toggle = uiToggleAt(&page, row);
    expect(toggle != nullptr && toggle->isEnabled() && toggle->isChecked(),
           "enabled mod shows a switched-on toggle at the row end");

    QScrollBar *bar = list->verticalScrollBar();
    bar->setValue(bar->maximum() / 2);
    app.processEvents();
    const int scrollBefore = bar->value();
    if (toggle != nullptr) toggle->click();
    app.processEvents();
    row = rowOf(QStringLiteral("mod-30.jar.disabled"));
    expect(!QFileInfo::exists(jar) && QFileInfo::exists(jar + QStringLiteral(".disabled")),
           "clicking the toggle renames the file to .disabled on disk");
    expect(row >= 0 && list->item(row)->checkState() == Qt::Unchecked &&
               list->item(row)->data(InstanceFilesPage::disabledRole()).toBool(),
           "after refresh the row shows disabled (toggle off, disabled role set)");
    expect(page.list() == list && list->viewport() == viewport,
           "refresh replaces model data only: same list, same viewport");
    expect(qAbs(bar->value() - scrollBefore) <= list->sizeHintForRow(0),
           "scroll position does not jump after the refresh",
           QStringLiteral("%1 -> %2").arg(scrollBefore).arg(bar->value()));

    if (const auto back = uiToggleAt(&page, row)) back->click();
    app.processEvents();
    row = rowOf(QStringLiteral("mod-30.jar"));
    expect(QFileInfo::exists(jar) && row >= 0 && list->item(row)->checkState() == Qt::Checked,
           "clicking it again renames back and the toggle is on again");

    // ---- 读屏：名字和开关状态在条目上 ----
    expect(row >= 0 && list->item(row)->data(Qt::AccessibleTextRole).toString() == QStringLiteral("mod-30.jar") &&
               (list->item(row)->flags() & Qt::ItemIsUserCheckable),
           "screen readers get the name (AccessibleTextRole) and a checkable state");

    // ---- 空格不改盘（原来那套行控件也不响应空格切换）----
    list->setCurrentRow(row);
    list->setFocus();
    QKeyEvent space(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(list, &space);
    QKeyEvent spaceUp(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    QApplication::sendEvent(list, &spaceUp);
    app.processEvents();
    expect(QFileInfo::exists(jar), "Space on a focused row does not rename the file");

    // ---- U10M 那条路：选着一条**在视口下面看不见**的行、拨它的开关 ----
    // 原来 clickRowAction() 先 scrollToItem() 把那一行滚进来，刷新再按挪过的位置还原 ——
    // 滚动凭空往下跳了几行（全量 wtfml.ui 里 27 → 35）。这里要的是一个像素都不差。
    const auto topIdentity = [list]() {
        for (int r = 0; r < list->count(); ++r) {
            if (list->visualItemRect(list->item(r)).bottom() > 0)
                return InstanceFilesPage::identityPath(list->item(r)->data(InstanceFilesPage::pathRole()).toString());
        }
        return QString();
    };
    list->clearSelection();
    bar->setValue(bar->maximum() / 2);
    app.processEvents();
    const int midValue = bar->value();
    const QString topBefore = topIdentity();
    int below = -1;
    for (int r = 0; r < list->count(); ++r) {
        if (list->visualItemRect(list->item(r)).top() > viewport->height() + list->sizeHintForRow(0) * 3) {
            below = r;
            break;
        }
    }
    const QString belowJar = below >= 0 ? uiItemPath(&page, below) : QString();
    expect(below >= 0, "U10M path: a row well below the visible area exists", QString::number(below));
    if (below >= 0) {
        list->item(below)->setSelected(true);
        if (const auto offscreen = uiToggleAt(&page, below)) offscreen->click();
        QEventLoop settle;
        QTimer::singleShot(50, &settle, &QEventLoop::quit);
        settle.exec();
        app.processEvents();
        expect(QFileInfo::exists(belowJar + QStringLiteral(".disabled")),
               "U10M path: toggling an off-screen selected row still renames it on disk");
        expect(bar->value() == midValue && topIdentity() == topBefore,
               "U10M path: the visible stretch does not move (same scroll value, same top row)",
               QStringLiteral("%1 -> %2 / %3 -> %4").arg(midValue).arg(bar->value()).arg(topBefore, topIdentity()));
    }

    // ---- #70 第二批 ①：键盘走到的当前行露出行尾「详情」按钮，鼠标时不露 ----
    {
        page.setBatchMode(true);  // 「详情」按钮只在批量页上有
        QEventLoop rebuilt;
        QTimer::singleShot(80, &rebuilt, &QEventLoop::quit);
        rebuilt.exec();
        bar->setValue(0);
        list->scrollToTop();
        app.processEvents();
        list->clearSelection();
        list->setCurrentRow(0, QItemSelectionModel::NoUpdate);
        page.activateWindow();
        list->setFocus(Qt::OtherFocusReason);
        app.processEvents();
        const QRect firstRow = list->visualItemRect(list->item(0));
        const auto rowImage = [list, firstRow]() { return list->viewport()->grab(firstRow).toImage(); };
        // 鼠标按一下（落在不吃事件的页面本身上）：把"最后一次输入是键盘"摘掉。
        const QPoint nowhere(2, 2);
        QMouseEvent mouseDown(QEvent::MouseButtonPress, nowhere, page.mapToGlobal(nowhere), Qt::LeftButton,
                              Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&page, &mouseDown);
        app.processEvents();
        const QImage mouseMode = rowImage();
        QKeyEvent keyDown(QEvent::KeyPress, Qt::Key_F13, Qt::NoModifier);
        QApplication::sendEvent(list, &keyDown);
        app.processEvents();
        const QImage keyboardMode = rowImage();
        expect(list->property("wtfmlKeyboardFocus").toBool() && keyboardMode != mouseMode,
               "keyboard-current row shows its end-of-row Details button (pixels differ from mouse mode)");
        QApplication::sendEvent(&page, &mouseDown);
        app.processEvents();
        expect(!list->property("wtfmlKeyboardFocus").toBool() && rowImage() == mouseMode,
               "a mouse press hides it again (back to the mouse-mode pixels)");
    }

    // ---- 守卫：行提示走自绘磨砂提示，屏幕上不出系统 QTipLabel（R6）----
    {
        const QRect firstRow = list->visualItemRect(list->item(0));
        const auto systemTipShown = [] {
            if (QToolTip::isVisible()) return true;
            for (QWidget *top : QApplication::topLevelWidgets()) {
                const bool isTip = QLatin1String(top->metaObject()->className()) == QLatin1String("QTipLabel");
                if (top->isVisible() && isTip) {
                    return true;
                }
            }
            return false;
        };
        // 扫行尾：开关、删除等按钮由代理的 helpEvent 出提示。
        bool anyPopup = false;
        bool anySystem = false;
        for (int x = firstRow.right() - 200; x < firstRow.right(); x += 4) {
            Popups::hideTooltip();
            QToolTip::hideText();
            const QPoint pos(x, firstRow.center().y());
            QHelpEvent help(QEvent::ToolTip, pos, viewport->mapToGlobal(pos));
            // 直接叫代理：全局驱动见到条目有提示会先接走事件，不会走到这里。
            list->itemDelegate()->helpEvent(&help, list, QStyleOptionViewItem(),
                                            list->indexFromItem(list->item(0)));
            anyPopup |= Popups::tooltipVisible();
            anySystem |= systemTipShown();
        }
        expect(anyPopup && !anySystem, "row tooltips use Popups (no system QTipLabel on screen)",
               QStringLiteral("popups=%1 system=%2").arg(anyPopup).arg(anySystem));
        Popups::hideTooltip();
        QToolTip::hideText();
    }

    // ---- 守卫：#525 R2 纯图标 autoRaise QToolButton 的 sizeHint 不受全局样式 padding 漂移 ----
    // 改前基线（77590b05，无 .QToolButton[autoRaise="true"] QSS）：
    //   m_buttonProbe（20×20 图标）= 28×27，instanceHeaderFolder（18×18 图标）= 26×25。
    // 任一处 padding 改动若把它们撑大，模组列表行尾列和实例页眉就会整体移位。
    {
        constexpr QSize kExpectedRowProbeHint(28, 27);
        constexpr QSize kExpectedHeaderFolderHint(26, 25);
        QToolButton *probe = nullptr;
        for (auto *btn : page.findChildren<QToolButton *>(QString(), Qt::FindDirectChildrenOnly)) {
            if (btn->autoRaise() && !btn->isVisible()) {
                probe = btn;
                break;
            }
        }
        const QSize probeHint = probe != nullptr ? probe->sizeHint() : QSize();
        const QSize rowDeleteSize = page.rowActionRect(0, InstanceFilesPage::RowAction::Delete).size();
        expect(probe != nullptr && probeHint == kExpectedRowProbeHint && rowDeleteSize == kExpectedRowProbeHint,
               "m_buttonProbe sizeHint matches 77590b05 baseline (28x27)",
               QStringLiteral("probe=%1x%2 rowRect=%3x%4")
                   .arg(probeHint.width())
                   .arg(probeHint.height())
                   .arg(rowDeleteSize.width())
                   .arg(rowDeleteSize.height()));

        InstanceSettingsDialog::GlobalValues global;
        InstanceSettingsDialog dialog(QStringLiteral("1.20.1"), QStringLiteral("1.20.1-Forge"),
                                      InstanceSettingsDialog::Override(), global, QStringList(), false);
        dialog.resize(900, 620);
        dialog.show();
        app.processEvents();
        auto *folder = dialog.findChild<QToolButton *>(QStringLiteral("instanceHeaderFolder"));
        const QSize folderHint = folder != nullptr ? folder->sizeHint() : QSize();
        expect(folder != nullptr && folderHint == kExpectedHeaderFolderHint,
               "instanceHeaderFolder sizeHint matches 77590b05 baseline (26x25)",
               QStringLiteral("folder=%1x%2").arg(folderHint.width()).arg(folderHint.height()));
    }

    printf("%s files-rows: %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
