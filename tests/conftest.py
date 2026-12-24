# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT


def pytest_configure(config):
    config.addinivalue_line("markers", "zephyr: runs rocket4's zephyr_pi (about 2 minutes a run)")
    config.addinivalue_line("markers", "slow: a sweep of many testbench runs (minutes on a loaded machine)")
