#include "Support.hpp"
int UiInstanceRowActionsChecks() {
    // #412：管理页左侧「实例列表」的实例行行尾快捷操作改成
    // 文件夹 / 收藏（五角星）/ 删除（危险色垃圾桶）/ 启动，不再有「⋯」和右键菜单；
    // 实例设置通过单击整行进入。服务端行仍用 Compact 布局（文件夹 / 更多 / 启动）。
    //
    // 快捷操作不是控件，是"画出来的一格"：几何的唯一出处是
    // `ListRowDelegate::actionRect()`，代理按它画、`MainWindow::eventFilter` 按它认下那一下、
    // `InstanceGroupDelegate::rowActionTip()` 按它弹话。
    {
        using Action = ListRowDelegate::Action;
        using Layout = ListRowDelegate::ActionLayout;
        const QRect row(0, 0, 600, ListRowDelegate::rowHeight());
        const QRect folder = ListRowDelegate::actionRect(row, Action::Folder, Layout::Instance);
        const QRect favorite = ListRowDelegate::actionRect(row, Action::Favorite, Layout::Instance);
        const QRect del = ListRowDelegate::actionRect(row, Action::Delete, Layout::Instance);
        const QRect launch = ListRowDelegate::actionRect(row, Action::Launch, Layout::Instance);

        // ---- a) 实例行右起次序：启动最右、垃圾桶、星标、文件夹最靠里；四格互不重叠、都在行内 ----
        check(launch.left() > del.left() && del.left() > favorite.left() &&
                  favorite.left() > folder.left(),
              "Z13a 实例行右起次序：▶ 启动 / 垃圾桶 / 星标 / 文件夹",
              QStringLiteral("%1/%2/%3/%4").arg(folder.left()).arg(favorite.left()).arg(del.left()).arg(launch.left()));
        check(!folder.intersects(favorite) && !folder.intersects(del) && !folder.intersects(launch) &&
                  !favorite.intersects(del) && !favorite.intersects(launch) && !del.intersects(launch) &&
                  row.contains(folder) && row.contains(favorite) && row.contains(del) && row.contains(launch),
              "Z13b 四个命中格两两不相交，且都装在行高里");
        check(ListRowDelegate::actionRect(row, Action::More, Layout::Instance).isNull(),
              "Z13c 实例布局里没有「⋯」（More）那一格");

        // Compact（服务端等）布局保持原样：文件夹 / 更多 / 启动三格。
        const QRect compactFolder = ListRowDelegate::actionRect(row, Action::Folder);
        const QRect compactMore = ListRowDelegate::actionRect(row, Action::More);
        check(compactFolder.left() < compactMore.left() && compactMore.left() < launch.left() &&
                  ListRowDelegate::actionRect(row, Action::Favorite).isNull() &&
                  ListRowDelegate::actionRect(row, Action::Delete).isNull(),
              "Z13c 服务端 Compact 布局仍是文件夹 / 更多 / 启动，没有星标和删除");

        // ---- b) 两档行高：实例行 60、组头 36 ----
        {
            QTreeWidget probe;
            auto *delegate = new InstanceGroupDelegate(&probe);
            delegate->setInlineRowActions(true);
            probe.setItemDelegate(delegate);
            auto *group = new QTreeWidgetItem(&probe);
            group->setText(0, QStringLiteral("可安装mod (3)"));
            group->setData(0, MainWindowUI::groupIdRole(), QStringLiteral("default-modded"));
            auto *item = new QTreeWidgetItem(group);
            item->setText(0, QStringLiteral("1.20.1"));
            item->setData(0, MainWindowUI::instanceIdRole(), QStringLiteral("1.20.1"));
            QStyleOptionViewItem opt;
            opt.font = probe.font();
            const int groupH = delegate->sizeHint(opt, probe.model()->index(0, 0)).height();
            const int rowH = delegate->sizeHint(opt, probe.model()->index(0, 0, probe.model()->index(0, 0))).height();
            check(groupH == InstanceGroupDelegate::groupRowHeight() && rowH == ListRowDelegate::rowHeight(),
                  "Z13d 组头 36px、实例行 60px（设计稿 manage 的两档）",
                  QStringLiteral("组 %1 / 行 %2").arg(groupH).arg(rowH));
        }

        // ---- c) rowActionTip() 逐格说话 ----
        {
            QStandardItemModel model;
            auto *item = new QStandardItem(QStringLiteral("1.20.1"));
            item->setData(true, MainWindowUI::rowPinRole());
            item->setData(false, MainWindowUI::rowUnpinRole());
            model.appendRow(item);
            const QModelIndex index = model.index(0, 0);
            check(InstanceGroupDelegate::rowActionTip(index, row, folder.center()) ==
                          MainWindowUI::rowOpenFolderTipText() &&
                      InstanceGroupDelegate::rowActionTip(index, row, favorite.center()) ==
                          MainWindowUI::rowPinTipText() &&
                      InstanceGroupDelegate::rowActionTip(index, row, del.center()) ==
                          MainWindowUI::rowDeleteInstanceTipText() &&
                      InstanceGroupDelegate::rowActionTip(index, row, launch.center()) ==
                          MainWindowUI::rowLaunchTipText(),
                  "Z13e 四格各说各的：打开文件夹 / 收藏 / 删除实例 / 启动",
                  InstanceGroupDelegate::rowActionTip(index, row, favorite.center()));
            check(InstanceGroupDelegate::rowActionTip(index, row, QPoint(row.left() + 2, row.center().y()))
                      .isEmpty(),
                  "Z13e 行里别的地方一个字都不弹（整行不是一个按钮）");
            item->setData(false, MainWindowUI::rowPinRole());
            item->setData(true, MainWindowUI::rowUnpinRole());
            check(InstanceGroupDelegate::rowActionTip(index, row, favorite.center()) ==
                      MainWindowUI::rowUnpinTipText(),
                  "Z13e 已收藏那一行同一格改说「取消收藏」",
                  InstanceGroupDelegate::rowActionTip(index, row, favorite.center()));
            item->setData(false, MainWindowUI::rowPinRole());
            item->setData(false, MainWindowUI::rowUnpinRole());
            check(InstanceGroupDelegate::rowActionTip(index, row, favorite.center()).isEmpty(),
                  "Z13e 没有收藏组时星标那一格不弹话（按钮藏起来）");

            QStandardItemModel groupModel;
            auto *groupItem = new QStandardItem(QStringLiteral("整合包 (3)"));
            groupItem->setData(QStringLiteral("default-modded"), MainWindowUI::groupIdRole());
            groupItem->setData(true, MainWindowUI::rowGroupGearRole());
            groupModel.appendRow(groupItem);
            const QModelIndex groupIndex = groupModel.index(0, 0);
            const QPoint groupGearCenter = InstanceGroupDelegate::gearRect(row).center();
            check(InstanceGroupDelegate::rowActionTip(groupIndex, row, groupGearCenter) ==
                      MainWindowUI::rowGroupGearTipText(),
                  "Z13e 组行那一半照旧：齿轮那一格说的是「这一组的更多操作」",
                  InstanceGroupDelegate::rowActionTip(groupIndex, row, groupGearCenter));
        }

        // ---- d) 星标与垃圾桶复用排版里那套线性图标，删除用危险色 ----
        {
            const QColor ink(Qt::black);
            const int side = MainWindowUI::instanceRowActionSize();
            const QImage starOutline = VersionIcons::line(QStringLiteral("star"), side, ink).toImage();
            const QImage starFilled = VersionIcons::line(QStringLiteral("star"), side, ink, 1.6, true).toImage();
            const QImage trash = VersionIcons::line(QStringLiteral("trash"), side, ink).toImage();
            const auto hasInk = [](const QImage &image) {
                for (int y = 0; y < image.height(); ++y) {
                    for (int x = 0; x < image.width(); ++x) {
                        if (qAlpha(image.pixel(x, y)) > 0) return true;
                    }
                }
                return false;
            };
            check(hasInk(starOutline) && hasInk(trash),
                  "Z13f 收藏星标和垃圾桶都复用线性图标，画得出笔画");
            check(starFilled != starOutline && hasInk(starFilled),
                  "Z13f 已收藏的实心星标与空心星标不是同一张图");
            check(trash != starOutline,
                  "Z13f 垃圾桶和星标不是同一张图");

            // 真渲染一次实例行：悬停时垃圾桶那一格里出现主题危险色。
            QTreeWidget probe;
            probe.setHeaderHidden(true);
            probe.setRootIsDecorated(false);
            probe.setMouseTracking(true);
            probe.viewport()->setAttribute(Qt::WA_Hover, true);
            probe.setItemDelegate(new InstanceGroupDelegate(&probe));
            auto *rowItem = new QTreeWidgetItem(&probe);
            rowItem->setText(0, QStringLiteral("1.20.1"));
            rowItem->setData(0, MainWindowUI::instanceIdRole(), QStringLiteral("1.20.1"));
            rowItem->setData(0, MainWindowUI::rowPinRole(), true);
            rowItem->setData(0, MainWindowUI::rowUnpinRole(), false);
            probe.resize(600, ListRowDelegate::rowHeight() + 4);
            probe.show();
            QApplication::processEvents();
            const QRect rowRect = probe.visualItemRect(rowItem);
            const QPoint at = rowRect.center();
            QHoverEvent hover(QEvent::HoverMove, QPointF(at),
                              QPointF(probe.viewport()->mapToGlobal(at)), QPointF(-1, -1));
            QApplication::sendEvent(probe.viewport(), &hover);
            QApplication::processEvents();
            const QImage shot = probe.viewport()->grab().toImage();
            const QRect delRect = ListRowDelegate::actionRect(rowRect, Action::Delete, Layout::Instance);
            const QColor danger = Theme::tokens().danger;
            const auto dist = [](const QColor &a, const QColor &b) {
                return qAbs(a.red() - b.red()) + qAbs(a.green() - b.green()) +
                       qAbs(a.blue() - b.blue());
            };
            int closest = 100000;
            for (int y = delRect.top(); y <= delRect.bottom(); ++y) {
                for (int x = delRect.left(); x <= delRect.right(); ++x) {
                    if (!shot.rect().contains(x, y)) continue;
                    const QColor pixel = shot.pixelColor(x, y);
                    if (pixel.alpha() > 0) closest = qMin(closest, dist(pixel, danger));
                }
            }
            check(closest <= 24,
                  "★ Z13g 悬停时垃圾桶那一格里有危险色像素（删除图标用危险提示色）",
                  QStringLiteral("与危险色 %1 最近距离 %2").arg(danger.name()).arg(closest));
        }
    }
    return 0;
}
