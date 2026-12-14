#pragma once

#include <QWidget>
#include <functional>

class QLabel;
class QListWidget;
class QPushButton;

class WelcomePage final : public QWidget
{
public:
    explicit WelcomePage(std::function<void()> open, std::function<void(const QString &)> openRecent,
                         std::function<void()> clear, QWidget *parent = nullptr);

    void setRecentFiles(const QStringList &paths);
    void retranslate();

private:
    QLabel *hint_;
    QLabel *recentTitle_;
    QLabel *empty_;
    QLabel *shortcut_;
    QListWidget *recent_;
    QPushButton *open_;
    QPushButton *clear_;
};

