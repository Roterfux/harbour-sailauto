// The special days of the year for the map: feasts (also the moving ones) and "Tag des ..."
#pragma once

#include <QColor>
#include <QDate>
#include <QString>
#include <QStringList>
#include <QVector>

struct FestiveDay {
    QString text;          // greeting of the day, empty = nothing special
    QStringList icons;     // drift over the map; "confetti" and "flag_at" are drawn, the rest are icons
    QVector<QColor> colors;
    bool feast = false;    // marked houses get lights in these colours
};

QDate easterSunday(int year);
FestiveDay festiveDay(const QDate &day);

// The vehicle that drives on the map around a feast
struct SeasonVehicle {
    int kind = -1; // see vehicles.cpp, -1 = the own one
    QString id;    // this feast in this year
};
SeasonVehicle seasonVehicle(const QDate &day);
