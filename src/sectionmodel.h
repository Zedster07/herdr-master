#pragma once

#include <QSortFilterProxyModel>
#include <functional>

#include "cardmodel.h"

// One row of cards (v0.5): Needs you (stopped, with open questions), Running (working or blocked), Background running
// (background shells, nothing else running) or Idle (everything else). Cards
// move between rows as soon as their status changes. Inside a row: blocked
// first, then cards that need you, then the most recently updated.
class SectionModel : public QSortFilterProxyModel {
    Q_OBJECT
    Q_PROPERTY(QString section READ section CONSTANT)
    Q_PROPERTY(int count READ count NOTIFY countsChanged)
    Q_PROPERTY(int openTotal READ openTotal NOTIFY countsChanged)

public:
    SectionModel(const QString &section, CardModel *cards, QObject *parent = nullptr);
    QString section() const { return m_section; }
    int count() const { return rowCount(); }
    int openTotal() const;
    // The agents in row order, for the tests.
    QStringList agents() const;
    // Only the agents this accepts (a project's board); none: every card.
    void setAccept(std::function<bool(const QString &agent)> accept);

signals:
    void countsChanged();

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    QString m_section;
    std::function<bool(const QString &)> m_accept;
};
