#include "festive.h"

QDate easterSunday(int y) // Gregorian calendar (Meeus/Jones/Butcher)
{
    const int a = y % 19, b = y / 100, c = y % 100, d = b / 4, e = b % 4, f = (b + 8) / 25, g = (b - f + 1) / 3;
    const int h = (19 * a + b - d - g + 15) % 30, i = c / 4, k = c % 4, l = (32 + 2 * e + 2 * i - h - k) % 7;
    const int m = (a + 11 * h + 22 * l) / 451, n = h + l - 7 * m + 114;
    return QDate(y, n / 31, n % 31 + 1);
}

FestiveDay festiveDay(const QDate &day)
{
    const QColor red(235, 60, 70), pink(255, 110, 160), gold(255, 196, 50), green(70, 190, 100), blue(70, 150, 240), violet(165, 105, 240),
        orange(255, 140, 40), brown(160, 105, 65), white(240, 240, 245), grey(150, 158, 175);
    auto make = [](const char *text, const char *icons, const QVector<QColor> &colors, bool feast = false) {
        return FestiveDay{QString::fromUtf8(text), QString::fromLatin1(icons).split(QLatin1Char(' ')), colors, feast};
    };
    // second Sunday of a month
    auto secondSunday = [&day](int month) { return day.month() == month && day.dayOfWeek() == 7 && day.day() >= 8 && day.day() <= 14; };
    const int fromEaster = int(easterSunday(day.year()).daysTo(day));
    if (fromEaster >= -1 && fromEaster <= 1) return make("Frohe Ostern!", "egg rabbit egg", {pink, gold, blue, green, violet}, true);
    if (secondSunday(5)) return make("Alles Liebe zum Muttertag!", "heart flower", {pink, red, violet}, true);
    if (secondSunday(6)) return make("Alles Gute zum Vatertag!", "star heart", {blue, gold, green}, true);
    switch (day.month() * 100 + day.day()) {
    case 101: return make("Prosit Neujahr!", "clover star", {green, gold}, true);
    case 106: return make("Heute ist Dreikönigstag", "star", {gold});
    case 214: return make("Alles Liebe zum Valentinstag!", "heart", {red, pink}, true);
    case 314: return make("Heute ist Pi-Tag: 3,14", "pi", {blue, violet, gold});
    case 317: return make("Heute ist St.-Patricks-Tag", "clover", {green});
    case 320: return make("Heute ist Weltglückstag", "smile", {gold, orange});
    case 322: return make("Heute ist Weltwassertag", "water", {blue});
    case 412: return make("Heute ist Tag der Raumfahrt", "rocket star", {grey, gold});
    case 422: return make("Heute ist Tag der Erde", "earth", {blue, green});
    case 423: return make("Heute ist Welttag des Buches", "book", {brown, blue, red});
    case 425: return make("Heute ist Tag des Baumes", "tree", {green});
    case 501: return make("Heute ist Tag der Arbeit", "flower", {red});
    case 504: return make("Heute ist Tag der Sternenkrieger", "sword star", {blue, green, red});
    case 520: return make("Heute ist Weltbienentag", "bee flower", {gold, orange});
    case 603: return make("Heute ist Weltfahrradtag", "bike", {green, blue, orange});
    case 608: return make("Heute ist Tag der Ozeane", "waves", {blue});
    case 621: return make("Heute ist Tag der Musik", "note", {violet, blue, pink});
    case 720: return make("Heute ist Tag der Mondlandung", "moon rocket", {gold, grey});
    case 808: return make("Heute ist Weltkatzentag", "cat paw", {orange, grey});
    case 826: return make("Heute ist Tag des Hundes", "dog paw", {brown, grey});
    case 919: return make("Heute ist Sprich-wie-ein-Pirat-Tag. Arrr!", "skull", {grey});
    case 1001: return make("Heute ist Tag des Kaffees", "coffee", {brown});
    case 1004: return make("Heute ist Welttierschutztag", "paw", {green, brown});
    case 1021: return make("Heute ist Tag der Zeitreise", "clock_fast", {blue, orange});
    case 1026: return make("Heute ist Nationalfeiertag", "flag_at", {red, white}, true);
    case 1031: return make("Fröhliches Halloween!", "pumpkin bat", {orange, violet}, true);
    case 1111: return make("Heute ist Martinstag", "candle", {gold, orange});
    case 1121: return make("Heute ist Welttag des Fernsehens", "television", {blue, grey});
    case 1224: case 1225: case 1226: return make("Frohe Weihnachten!", "star pine", {gold, green});
    case 1231: return make("Guten Rutsch!", "clover star", {green, gold});
    }
    if (fromEaster >= -52 && fromEaster <= -47) // Thursday to Shrove Tuesday
        return make("Lustigen Fasching!", "confetti confetti party confetti", {red, gold, green, blue, violet, pink}, true);
    return FestiveDay();
}

SeasonVehicle seasonVehicle(const QDate &day)
{
    const int md = day.month() * 100 + day.day(), fromEaster = int(easterSunday(day.year()).daysTo(day));
    int kind = -1;
    if (md == 1231 || md == 101) kind = 14;                     // rocket
    else if (md >= 1224 && md <= 1226) kind = 13;               // Christkind
    else if (md >= 1201 || md <= 106) kind = 12;                // reindeer sleigh
    else if (fromEaster >= -7 && fromEaster <= 1) kind = 15;    // Easter bunny, from Palm Sunday on
    else if (fromEaster >= -52 && fromEaster <= -47) kind = 16; // carnival float
    if (kind < 0) return SeasonVehicle();
    return SeasonVehicle{kind, QStringLiteral("%1-%2").arg(kind).arg(day.addMonths(-6).year())}; // one winter, one id
}
