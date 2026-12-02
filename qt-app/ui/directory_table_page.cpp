#include "directory_table_page.h"

#include "theme.h"

#include <QFrame>
#include <QHeaderView>
#include <QLabel>
#include <QTableView>
#include <QVBoxLayout>

DirectoryTableModel::DirectoryTableModel(QObject *parent)
    : QAbstractTableModel(parent)
{
}

void DirectoryTableModel::setItems(const QList<DirInfo> &items)
{
    beginResetModel();
    m_items = items;
    m_total = 0;
    for (const auto &item : m_items) {
        m_total += item.sizeBytes;
    }
    endResetModel();
}

int DirectoryTableModel::rowCount(const QModelIndex &) const
{
    return m_items.size();
}

int DirectoryTableModel::columnCount(const QModelIndex &) const
{
    return 4;
}

QVariant DirectoryTableModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_items.size()) {
        return {};
    }
    const auto &item = m_items[index.row()];
    if (role == Qt::DisplayRole) {
        switch (index.column()) {
        case 0: return item.name;
        case 1: return QString::number(double(item.sizeBytes) / 1073741824.0, 'f', 2) + " GiB";
        case 2: return item.fileCount;
        case 3: return m_total ? QString::number(double(item.sizeBytes) * 100.0 / m_total, 'f', 1) + "%" : "0%";
        default: return {};
        }
    }
    if (role == Qt::UserRole && index.column() == 0) {
        return item.path;
    }
    return {};
}

QVariant DirectoryTableModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return {};
    }
    switch (section) {
    case 0: return QStringLiteral("目录");
    case 1: return QStringLiteral("大小");
    case 2: return QStringLiteral("文件数");
    case 3: return QStringLiteral("占比");
    default: return QString();
    }
}

DirectoryTablePage::DirectoryTablePage(QWidget *parent)
    : QWidget(parent), m_model(new DirectoryTableModel(this)), m_title(new QLabel(QStringLiteral("目录")))
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(Theme::Spacing::M, Theme::Spacing::S, Theme::Spacing::M, Theme::Spacing::M);
    layout->setSpacing(Theme::Spacing::S);

    m_title->setObjectName(QStringLiteral("Section"));
    layout->addWidget(m_title);

    auto *table = new QTableView(this);
    table->setModel(m_model);
    table->setSortingEnabled(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->setShowGrid(false);
    table->setFrameShape(QFrame::NoFrame);
    table->setWordWrap(false);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(Theme::Metrics::TableRowHeight);
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setHighlightSections(false);
    table->horizontalHeader()->setFont(Theme::fontTableHeader());
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setFixedHeight(30);
    layout->addWidget(table, 1);
}

void DirectoryTablePage::setDirectory(const QString &path, const QList<DirInfo> &items)
{
    m_title->setText(path);
    m_model->setItems(items);
}
