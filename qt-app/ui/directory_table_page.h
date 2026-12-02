#pragma once

#include "types.h"
#include <QAbstractTableModel>
#include <QWidget>

class QLabel;

class DirectoryTableModel : public QAbstractTableModel
{
    Q_OBJECT
public:
    explicit DirectoryTableModel(QObject *parent = nullptr);
    void setItems(const QList<DirInfo> &items);
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

private:
    QList<DirInfo> m_items;
    quint64 m_total = 0;
};

class DirectoryTablePage : public QWidget
{
    Q_OBJECT
public:
    explicit DirectoryTablePage(QWidget *parent = nullptr);
    void setDirectory(const QString &path, const QList<DirInfo> &items);

private:
    DirectoryTableModel *m_model;
    QLabel *m_title;
};
