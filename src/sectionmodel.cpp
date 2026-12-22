#include "sectionmodel.h"

SectionModel::SectionModel(const QString &section, CardModel *cards, QObject *parent)
    : QSortFilterProxyModel(parent), m_section(section) {
    setSourceModel(cards);
    setDynamicSortFilter(true);
    sort(0);
    for (auto signal : {&QAbstractItemModel::rowsInserted, &QAbstractItemModel::rowsRemoved})
        connect(this, signal, this, &SectionModel::countsChanged);
    connect(this, &QAbstractItemModel::modelReset, this, &SectionModel::countsChanged);
    connect(this, &QAbstractItemModel::layoutChanged, this, &SectionModel::countsChanged);
    connect(this, &QAbstractItemModel::dataChanged, this, &SectionModel::countsChanged);
}

bool SectionModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const {
    const QModelIndex index = sourceModel()->index(sourceRow, 0, sourceParent);
    if (m_accept && !m_accept(index.data(CardModel::AgentRole).toString()))
        return false;
    return index.data(CardModel::SectionRole).toString() == m_section;
}

void SectionModel::setAccept(std::function<bool(const QString &agent)> accept) {
    beginFilterChange();
    m_accept = std::move(accept);
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
}

bool SectionModel::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    // Master's questions always lead their row (PROTOCOL.md section 17).
    auto master = [](const QModelIndex &i) { return i.data(CardModel::AgentRole).toString() == "master"; };
    if (master(left) != master(right))
        return master(left);
    auto blocked = [](const QModelIndex &i) { return i.data(CardModel::LiveStatusRole).toString() == "blocked"; };
    // Needs you = has questions still open (answered ones don't count).
    auto needsYou = [](const QModelIndex &i) { return i.data(CardModel::OpenCountRole).toInt() > 0; };
    if (blocked(left) != blocked(right))
        return blocked(left);
    if (needsYou(left) != needsYou(right))
        return needsYou(left);
    const QString l = left.data(CardModel::UpdatedAtRole).toString(), r = right.data(CardModel::UpdatedAtRole).toString();
    if (l != r)
        return l > r;
    return left.data(CardModel::AgentRole).toString() < right.data(CardModel::AgentRole).toString();
}

int SectionModel::openTotal() const {
    int total = 0;
    for (int i = 0; i < rowCount(); ++i)
        total += index(i, 0).data(CardModel::OpenCountRole).toInt();
    return total;
}

QStringList SectionModel::agents() const {
    QStringList list;
    for (int i = 0; i < rowCount(); ++i)
        list << index(i, 0).data(CardModel::AgentRole).toString();
    return list;
}
