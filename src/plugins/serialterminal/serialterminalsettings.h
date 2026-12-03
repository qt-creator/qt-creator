// Copyright (C) 2018 Benjamin Balga
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QByteArray>
#include <QLoggingCategory>
#include <QPair>
#include <QSerialPort>
#include <QString>
#include <QVector>

namespace Utils { class QtcSettings; }

namespace SerialTerminal::Internal {

Q_DECLARE_LOGGING_CATEGORY(serialTerminalLog)

class Settings {
public:
    explicit Settings();

    bool edited = false;
    qint32 baudRate = 9600;
    QSerialPort::DataBits dataBits = QSerialPort::Data8;
    QSerialPort::Parity parity = QSerialPort::NoParity;
    QSerialPort::StopBits stopBits = QSerialPort::OneStop;
    QSerialPort::FlowControl flowControl = QSerialPort::NoFlowControl;

    QString portName;

    bool initialDtrState = false;
    bool initialRtsState = false;
    unsigned int defaultLineEndingIndex;
    QVector<QPair<QString, QByteArray>> lineEndings;

    bool clearInputOnSend = false;

    void save(Utils::QtcSettings *settings);
    void load(Utils::QtcSettings *settings);

    void setBaudRate(qint32 br);
    void setPortName(const QString &name);
    void setInitialDtrState(bool state);
    void setInitialRtsState(bool state);

    QByteArray defaultLineEnding() const;
    QString defaultLineEndingText() const;
    void setDefaultLineEndingIndex(unsigned int index);

private:
    void saveLineEndings(Utils::QtcSettings &settings);
    void loadLineEndings(Utils::QtcSettings &settings);
};

} // namespace SerialTerminal::Internal
