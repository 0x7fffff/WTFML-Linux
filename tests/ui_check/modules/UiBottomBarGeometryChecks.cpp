#include "Support.hpp"
int UiBottomBarGeometryChecks(MainWindowUI &ui, QFrame * &bar) {
    // 底栏现在挂在导航轨底部；窗口窄于 1024 时轨折成图标轨、文字收起。这一节量的是展开那一档。
    QWidget *const host = bar->window();
    const QSize hostSize = host->size();
    host->resize(1280, 800);
    QApplication::processEvents();

    {
        QLabel *avatar = ui.getAvatarLabel();
        QLabel *account = ui.getAccountLabel();
        QLabel *status = ui.getStatusLabel();
        QProgressBar *progress = ui.getProgressBar();
        QLabel *runState = ui.getRunStateLabel();
        QLabel *runDetail = ui.getRunStateDetailLabel();
        QLabel *mark = ui.getRunStateMarkLabel();

        check(avatar != nullptr && account != nullptr && status != nullptr && progress != nullptr &&
                  runState != nullptr && runDetail != nullptr && mark != nullptr,
              "七块控件都在（头像/用户名/进度文字/进度条/状态正文/状态副行/运行图标）");
        if (avatar != nullptr && account != nullptr && status != nullptr && progress != nullptr &&
            runState != nullptr && runDetail != nullptr && mark != nullptr) {
            // 中间那格：**那一枚环就是任务中心图标**，没有任务时也亮着；那句占位话
            // 在展开轨里写「任务中心」，点一下展开任务中心。
            check(progress->isVisible() && status->isVisible(),
                  "一开始没有任务：进度环留着（任务中心图标），那句占位话也亮着",
                  QStringLiteral("进度环 %1 / 那句话 %2")
                      .arg(progress->isVisible() ? QStringLiteral("亮") : QStringLiteral("藏"))
                      .arg(status->isVisible() ? QStringLiteral("亮") : QStringLiteral("藏")));
            // 左下角：没有实例在跑时那两行先藏着（MainWindow 每次重画底栏会摆状态）。
            check(!runState->isVisible() && !runDetail->isVisible(),
                  "一开始运行状态那两行也是藏着的");
            // 那颗运行图标也一样：界面自己不知道状态（颜色是 MainWindow 按状态给的），
            // 所以初值跟那两行一起藏着 —— 不然会先亮一个"没有含义的颜色"再被改掉。
            check(!mark->isVisible(), "一开始那颗运行图标也是藏着的");

            // 两格的左右顺序：运行状态 → 任务摘要（进度）→ 工具箱。
            // 右边那一格（头像 + 用户名）整个在主页右上那张账号卡片里 —— `accountButton`
            // 还在、业务层照旧往里写数据，但它**不进布局**（`hide()`），所以它里面那几样
            // （头像/用户名/第二行）的几何是"没人给它分位置"的旧值，**不能**再拿它们当
            // "右边那一格"来量。右下角是跨页面的「工具箱」入口（`toolboxButton`，宽度和
            // 左边那格一样、也是 170）。
            // NOTE: 量之前必须先把要量的控件显示出来 —— 布局不给隐藏的控件分位置，
            // 藏着的控件几何停在旧值（通常是 0），拿它比大小等于没比。
            progress->show();
            status->show();
            ui.setRunStateCount(1);
            runState->show();
            runDetail->show();
            mark->show();
            QApplication::processEvents();
            QPushButton *accCell = ui.getAccountButton();
            QPushButton *toolsCell = ui.getToolboxButton();
            check(accCell != nullptr && toolsCell != nullptr,
                  "底栏那两格（隐藏的账号格 + 工具箱入口）都在");
            check(accCell != nullptr && !accCell->isVisible(),
                  "底栏右边那一格（账号那组）不显示了 —— 入口整个收进主页右上那张卡片",
                  accCell != nullptr ? QStringLiteral("visible=%1").arg(accCell->isVisible())
                                     : QString());
            check(toolsCell != nullptr && toolsCell->isVisible(),
                  "右下角换成了跨页面的「工具箱」入口");
            // 轨底部从上到下：任务卡（进度环 + 摘要）/ 运行状态 / 工具箱。
            const auto centerY = [bar](QWidget *w) {
                return w->mapTo(bar, w->rect().center()).y();
            };
            check(centerY(progress) < centerY(runState), "任务卡在运行状态那格上面",
                  QString("%1 / %2").arg(centerY(progress)).arg(centerY(runState)));
            if (toolsCell != nullptr) {
                check(centerY(runState) < centerY(toolsCell),
                      "运行状态那格在工具箱上面（从上到下：任务卡 / 运行状态 / 工具箱）",
                      QString("%1 / %2").arg(centerY(runState)).arg(centerY(toolsCell)));
            }
            check(avatar->mapTo(bar, QPoint(0, 0)).x() < account->mapTo(bar, QPoint(0, 0)).x(),
                  "用户名在头像右边（账户那一组内部）");

            // 中间那格**不吃掉全部富余宽度**：左右各留空档，两头都留白所以它还居中。
            // 右边那头拿**工具箱**那格的左边缘当参照 —— 隐藏的账号格里那颗头像不在
            // 布局里，拿它量出来的空档是负的，等于没量。
            // 头像是个正方形方块（不加 border-radius，这里只量尺寸）
            check(avatar->width() == avatar->height() && avatar->width() == 32,
                  "头像是 32x32 的方块",
                  QString("%1x%2").arg(avatar->width()).arg(avatar->height()));
            check(avatar->text() == QStringLiteral("?") && !account->text().isEmpty(),
                  "界面没搭完时头像画问号、用户名有占位文字",
                  avatar->text() + " / " + account->text());

            // 运行状态那一格的两行文字：正文的出处就在界面上，两个验证工程都引它，
            // 免得产品里改一个字、两边测试各写一遍字面量。
            check(MainWindowUI::runStateRunningCountText(1) == QStringLiteral("1 个进程运行中"),
                  "状态正文是「%1 个进程运行中」", MainWindowUI::runStateRunningCountText(1));
            check(runState->alignment().testFlag(Qt::AlignLeft) &&
                      runDetail->alignment().testFlag(Qt::AlignLeft),
                  "两行都靠左对齐（贴着窗口左下角）");
            check(runDetail->mapTo(bar, QPoint(0, 0)).y() > runState->mapTo(bar, QPoint(0, 0)).y(),
                  "实例名那行在状态正文下面");

            // ---- 那枚运行图标摆在哪 ----
            // 它和导航项 / 工具箱同一套 20 见方 + 14 图文间距，第一行文字在它右边；
            // 第二行住同一个文字列，所以两行文字自然左对齐。
            check(mark->width() == mark->height() &&
                      mark->width() == MainWindowUI::runStateMarkSize(),
                  "运行图标是正方形（边长走唯一出处 runStateMarkSize()）",
                  QStringLiteral("%1x%2 / 该是 %3")
                      .arg(mark->width()).arg(mark->height())
                      .arg(MainWindowUI::runStateMarkSize()));
            const int markLeft = mark->mapTo(bar, QPoint(0, 0)).x();
            const int runLeft = runState->mapTo(bar, QPoint(0, 0)).x();
            check(markLeft < runLeft, "运行图标在第一行文字左边",
                  QStringLiteral("图标 %1 / 文字 %2").arg(markLeft).arg(runLeft));
            // 它左边只有这一格自己的左内边距（和导航项的图标对齐），没有别的空档。
            QPushButton *const runBtn = ui.getRunStateButton();
            const int runBtnLeft = runBtn->mapTo(bar, QPoint(0, 0)).x() +
                                   (runBtn->layout() != nullptr ? runBtn->layout()->contentsMargins().left() : 0);
            check(markLeft == runBtnLeft, "运行图标是这一格里的第一个东西（左边只有那一格的内边距）",
                  QStringLiteral("图标 x=%1 / 那一格的左边 x=%2").arg(markLeft).arg(runBtnLeft));
            // 和第一行**同一行**：竖直方向的两条中线对得上。
            const int markMid = mark->mapTo(bar, mark->rect().center()).y();
            const int runMid = runState->mapTo(bar, runState->rect().center()).y();
            check(qAbs(markMid - runMid) <= 2, "运行图标和第一行文字竖直居中对齐（差在 2 px 内）",
                  QStringLiteral("图标中线 %1 / 文字中线 %2").arg(markMid).arg(runMid));
            check(markMid < runDetail->mapTo(bar, runDetail->rect().center()).y(),
                  "运行图标**不是**摆在两行中间的那个位置（它在第一行上）",
                  QStringLiteral("图标中线 %1 / 第二行中线 %2")
                      .arg(markMid)
                      .arg(runDetail->mapTo(bar, runDetail->rect().center()).y()));
            // 第二行按图标那一段**实际**宽度缩进，两行文字的左边对齐。
            const int markBand = runLeft - markLeft;
            const int runDetailTextLeft = runDetail->mapTo(bar, runDetail->contentsRect().topLeft()).x();
            check(runDetailTextLeft == runState->mapTo(bar, runState->contentsRect().topLeft()).x() &&
                      runDetail->contentsMargins().left() == markBand,
                  "第二行按图标那一段实际宽度缩进，两行文字的左边对齐",
                  QStringLiteral("第一行 x=%1 / 第二行 x=%2 / 缩进 %3 px / 图标段 %4 px")
                      .arg(runLeft)
                      .arg(runDetailTextLeft)
                      .arg(runDetail->contentsMargins().left())
                      .arg(markBand));
            // 这一格的宽度预算要**对得上**：左边内边距 + 图标段 + 文字宽 + 右边内边距 = 整格。
            check(MainWindowUI::bottomBarRailRowInset() +
                      MainWindowUI::bottomBarRunStateMarkWidth() +
                      MainWindowUI::bottomBarRunStateTextWidth() +
                      MainWindowUI::bottomBarRailRowRightPadding() ==
                  MainWindowUI::bottomBarRunStateColumnWidth(),
                  "那一格的宽度预算加得起来（内边距 + 图标段 + 文字上限 + 内边距 = 整格）",
                  QStringLiteral("%1 + %2 + %3 + %4 vs %5")
                      .arg(MainWindowUI::bottomBarRailRowInset())
                      .arg(MainWindowUI::bottomBarRunStateMarkWidth())
                      .arg(MainWindowUI::bottomBarRunStateTextWidth())
                      .arg(MainWindowUI::bottomBarRailRowRightPadding())
                      .arg(MainWindowUI::bottomBarRunStateColumnWidth()));
            // 两行**留给字**的宽度必须一样：第一行图标另占一格，第二行用 contentsMargins
            // 缩进同样多，所以第二行控件本身的上限要多出图标那一段。
            const int row1TextBand = runState->maximumWidth() - runState->contentsMargins().left();
            const int row2TextBand = runDetail->maximumWidth() - runDetail->contentsMargins().left();
            check(row1TextBand == row2TextBand &&
                      runState->maximumWidth() == MainWindowUI::bottomBarRunStateTextWidth() &&
                      runDetail->maximumWidth() ==
                          MainWindowUI::bottomBarRunStateTextWidth() +
                              MainWindowUI::bottomBarRunStateMarkWidth(),
                  "两行留给字的宽度一样（都是 bottomBarRunStateTextWidth()）",
                  QStringLiteral("第一行 %1 px / 第二行 %2 px（上限 %3 / %4）")
                      .arg(row1TextBand)
                      .arg(row2TextBand)
                      .arg(runState->maximumWidth())
                      .arg(runDetail->maximumWidth()));
            // 图标轨（<1024）里任务卡只剩那枚环：没有任务时环也得在，否则整颗按钮缩成白框。
            host->resize(900, 800);
            QApplication::processEvents();
            ui.setBottomBarTaskSummary(MainWindowUI::BottomBarTaskSummary());
            QApplication::processEvents();
            check(progress->isVisible(),
                  "图标轨里没有任务时进度环仍然显示（任务中心图标不消失）");
            host->resize(1280, 800);
            QApplication::processEvents();

            // 收尾：**把那一格还成开局那一份**（环留着，它是任务中心图标）。
            ui.setBottomBarTaskSummary(MainWindowUI::BottomBarTaskSummary());
            runState->hide();
            runDetail->hide();
            mark->hide();
            QApplication::processEvents();
        }
    }
    host->resize(hostSize);
    QApplication::processEvents();
 return 0;
}




