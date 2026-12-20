# SPDX-License-Identifier: MIT
# Adaptive fastener matching: a closed bolt table parsed into Size groups by
# d, the group chosen for a tapped/clearance hole, the standard length that
# meets a needed length, and the nearest standard length (tests/
# fastener_match.cpp, library/FastenerMatch.cpp), and its first design
# generator module's standard hole/length calculation.
target_sources(test_app PRIVATE tests/fastener_match.cpp
  library/FastenerMatch.cpp library/FastenerMatch.hpp
  library/BoltConnectionGenerator.cpp library/BoltConnectionGenerator.hpp)
