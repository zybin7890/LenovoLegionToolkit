#pragma once
#include "llt/types.hpp"
#include <QSettings>
#include <QVBoxLayout>
#include <functional>

std::function<void(const llt::SystemSnapshot&)> addPlatformSettings(
    QVBoxLayout*, QVBoxLayout*, QVBoxLayout*, QVBoxLayout*, QVBoxLayout*, QSettings&, bool,
    std::function<void()>, std::function<void()>, std::function<void()>);
void addBackupSettings(QVBoxLayout*, QSettings&, bool);
bool platformSettingsTest();
