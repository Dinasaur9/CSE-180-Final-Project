#!/usr/bin/env bash

# Activate the Python virtual environment
source /.venv/bin/activate

# Load ROS2 Jazzy
source /opt/ros/jazzy/setup.bash

# Prioritize compatible Python dependencies
export PYTHONPATH="/.venv/lib/python3.12/site-packages:${PYTHONPATH:-}"

# Load the project workspace
source /MRTP/install/local_setup.bash

# Remove stale reference to the old detector package
export AMENT_PREFIX_PATH="$(printf '%s' "$AMENT_PREFIX_PATH" | tr ':' '\n' | grep -v '^/MRTP/install/person_detector$' | paste -sd ':' -)"

echo "Detector environment configured successfully."
