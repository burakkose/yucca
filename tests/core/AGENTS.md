# Core Tests Guide

Tests here exercise public core APIs without Windows.

- Prefer behavior names over coverage-oriented names.
- Cover command parsing, config parsing, classification, and layout effects.
- Do not depend on test order.
- Coverage must stay at 100 percent line coverage for `modules/core` and
  `modules/runtime`, while tests remain readable and scenario-focused.
