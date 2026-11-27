// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "detachablewidget.h"

#include "qtdesignwidgets.h"
#include "shutdownguard.h"
#include "stylehelper.h"
#include "theme/theme.h"
#include "utilstr.h"

#include <QAbstractButton>
#include <QEvent>
#include <QLabel>
#include <QPointer>
#include <QVBoxLayout>

/*!
    \class Utils::DetachableWidget
    \inmodule QtCreator

    \brief The DetachableWidget class shows a widget in place or in a window
    of its own.

    The content can move into a separate window and back, as the checkable
    detach button asks. While it is in the window, the DetachableWidget shows
    a note with a button that brings the content back. Closing the window
    brings it back as well.

    When the DetachableWidget is deleted while its content is in the window,
    for example because a side bar replaces it with another view, the window
    keeps the content. Closing the window then deletes both, and so does
    shutting down.
*/

namespace Utils {

class DetachableWidgetPrivate
{
public:
    QWidget *content = nullptr;
    QAbstractButton *detachButton = nullptr;
    QWidget *placeholder = nullptr;
    QVBoxLayout *layout = nullptr;
    QPointer<QWidget> window;
};

/*!
    Creates a widget that shows \a content, with \a detachButton moving it into
    a separate window and back. While the content is in the window, the widget
    shows \a placeholderText. The widget takes the window title of \a content.
*/
DetachableWidget::DetachableWidget(QWidget *content,
                                   QAbstractButton *detachButton,
                                   const QString &placeholderText,
                                   QWidget *parent)
    : QWidget(parent)
    , d(new DetachableWidgetPrivate)
{
    using namespace StyleHelper::SpacingTokens;

    d->content = content;
    d->detachButton = detachButton;
    setWindowTitle(content->windowTitle());

    d->placeholder = new QWidget;
    auto label = new QLabel(placeholderText);
    label->setWordWrap(true);
    label->setAlignment(Qt::AlignCenter);
    QPalette palette = label->palette();
    palette.setColor(QPalette::WindowText, creatorColor(Theme::Token_Text_Muted));
    label->setPalette(palette);
    auto showHereButton = new QtcButton(Tr::tr("Show Here"), QtcButton::SmallSecondary);
    connect(showHereButton, &QAbstractButton::clicked, this, [this] { setDetached(false); });
    auto placeholderLayout = new QVBoxLayout(d->placeholder);
    placeholderLayout->setContentsMargins(PaddingHXl, PaddingVXl, PaddingHXl, PaddingVXl);
    placeholderLayout->setSpacing(GapVM);
    placeholderLayout->addStretch();
    placeholderLayout->addWidget(label);
    placeholderLayout->addWidget(showHereButton, 0, Qt::AlignHCenter);
    placeholderLayout->addStretch();
    d->placeholder->hide();

    d->layout = new QVBoxLayout(this);
    d->layout->setContentsMargins(0, 0, 0, 0);
    d->layout->setSpacing(0);
    d->layout->addWidget(content);
    d->layout->addWidget(d->placeholder);

    detachButton->setCheckable(true);
    connect(detachButton, &QAbstractButton::toggled, this, &DetachableWidget::setDetached);
}

DetachableWidget::~DetachableWidget()
{
    if (QWidget *window = d->window) {
        window->removeEventFilter(this);
        window->setAttribute(Qt::WA_DeleteOnClose);
        connect(d->detachButton, &QAbstractButton::toggled, window, [window](bool detached) {
            if (!detached)
                window->close();
        });
    }
    delete d;
}

/*!
    Returns the widget that is shown in place or in the separate window.
*/
QWidget *DetachableWidget::content() const
{
    return d->content;
}

/*!
    Returns whether the content is shown in the separate window.
*/
bool DetachableWidget::isDetached() const
{
    return d->window;
}

/*!
    Moves the content into a separate window if \a detached is \c true, and
    back otherwise.
*/
void DetachableWidget::setDetached(bool detached)
{
    if (detached != isDetached()) {
        if (detached) {
            auto window = new QWidget(nullptr, Qt::Window);
            window->setAttribute(Qt::WA_QuitOnClose, false);
            window->setWindowTitle(windowTitle());
            window->installEventFilter(this);
            connect(shutdownGuard(), &QObject::destroyed, window, [window] { delete window; });
            auto windowLayout = new QVBoxLayout(window);
            windowLayout->setContentsMargins(0, 0, 0, 0);
            const QSize size = d->content->size();
            windowLayout->addWidget(d->content);
            d->content->show();
            d->placeholder->show();
            window->resize(size);
            window->show();
            d->window = window;
        } else {
            QWidget *window = d->window;
            d->window = nullptr;
            d->placeholder->hide();
            d->layout->insertWidget(0, d->content);
            d->content->show();
            window->removeEventFilter(this);
            window->deleteLater();
        }
    }
    const QSignalBlocker blocker(d->detachButton);
    d->detachButton->setChecked(detached);
}

bool DetachableWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == d->window && event->type() == QEvent::Close)
        setDetached(false);
    return QWidget::eventFilter(watched, event);
}

} // namespace Utils
