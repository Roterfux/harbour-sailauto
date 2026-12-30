// Short sound at the destination, one for every vehicle (nav/vehicles.h).
// All of them are made up here from tones and noise, no recordings.
#pragma once

#include <QVector>

QVector<float> arrivalSound(int kind, int rate); // mono, -1 .. 1
