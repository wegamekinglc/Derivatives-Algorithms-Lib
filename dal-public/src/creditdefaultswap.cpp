// Core CDS pricing and hazard bootstrapping now reside in dal-cpp/dal/curve/survivaljacobian.cpp
// so core xVA credit risk engines can reuse them without reversing the dal-cpp <- dal-public dependency.
#include <dal-public/src/assetcashflows.hpp>
