/**
 * @file JavaRuntimeCombo.hpp
 * @brief 客户端和服务端共用的 Java 选择框。列表标明主版本，编辑框只保存路径。
 */
#pragma once

#include "InputSizing.hpp"
#include "WheelSafeComboBox.hpp"
#include <QDir>
#include <QLineEdit>
#include <QMap>
#include <QSignalBlocker>
#include <QStyledItemDelegate>

namespace JavaRuntimeCombo {
class JavaRuntimeChoiceDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        option->text = index.data(Qt::UserRole).toString();
    }
};

inline QComboBox *create(QWidget *parent) {
    auto *combo = new WheelSafeComboBox(parent);
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setItemDelegate(new JavaRuntimeChoiceDelegate(combo));
    combo->view()->setTextElideMode(Qt::ElideMiddle);
    InputSizing::longValue(combo, "java.exe 路径：深度不定");  // i18n-ignore
    return combo;
}

inline void fill(QComboBox *combo, const QMap<int, QStringList> &choices, const QString &inherit = {}) {
    // 扫描返回时用户可能正在输入。替换列表不能触发保存，也不能覆盖输入。
    auto *edit = combo->lineEdit();
    const QString pathBeforeScan = edit->text();
    const int cursor = edit->cursorPosition();
    const QSignalBlocker blockCombo(combo), blockEdit(edit);
    combo->clear();
    if (!inherit.isEmpty()) combo->addItem(QString(), inherit);
    for (auto it = choices.cbegin(); it != choices.cend(); ++it) {
        for (const QString &path : it.value()) {
            const QString display = QDir::toNativeSeparators(path);
            combo->addItem(path, QStringLiteral("Java %1 · %2").arg(it.key()).arg(display));
            combo->setItemData(combo->count() - 1, display, Qt::ToolTipRole);
        }
    }
    combo->setCurrentIndex(combo->findText(pathBeforeScan));
    combo->setEditText(pathBeforeScan);
    edit->setCursorPosition(cursor);
}
}  // namespace JavaRuntimeCombo
