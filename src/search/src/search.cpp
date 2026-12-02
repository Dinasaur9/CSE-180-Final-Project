
// CSE180 Final Project -- TEMPORARY warehouse navigation test
//
// Uses the warehouse's actual starting pose.
// Keeps the original 9 waypoints unchanged.
// Waits for Nav2 action servers without calling WaitUntilNav2Active().
//
// Restore the original search.cpp after testing.

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "geometry_msgs/msg/pose.hpp"
#include "navigation/navigation.hpp"

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "nav2_msgs/action/spin.hpp"
#include "rclcpp_action/rclcpp_action.hpp"

// ---------------------------------------------------------------------------
// Warehouse configuration
// ---------------------------------------------------------------------------
constexpr double START_X = 2.12;
constexpr double START_Y = -21.30;
constexpr double START_YAW = 1.57;

// ---------------------------------------------------------------------------
// Waypoints (warehouse map frame)
// ---------------------------------------------------------------------------
struct Waypoint
{
  std::string name;
  double x;
  double y;
  bool spin;
};

// const std::vector<Waypoint> WAYPOINTS =
// {
//   {"P1 back left",                     -12.30,  4.00, true},
//   {"P2 back right",                    -12.30, -5.30, true},
//   {"P3 back middle, before red crates", -0.72,  0.58, true},
//   {"P4 between aisles red/brown",        4.00,  3.36, true},
//   {"P5 between aisles brown/blue",       8.55,  3.40, true},
//   {"P6 behind blue",                    11.16,  3.40, true},
//   {"P7 stock pile next to blue",         9.95, -3.70, true},
//   {"P8 middle of stacks",                4.21, -3.70, true},
//   {"P9 stacks close to red",             1.60, -3.70, true},
// };
const std::vector<Waypoint> WAYPOINTS =
{
  {"P1",   2.13, -11.83, true},
  {"P2",  -5.26, -11.83, true},
  {"P3", -12.69, -11.82, true},
  {"P4",  11.70, -11.84, true},
  {"P5",  11.69, -18.45, true},
  {"P6",  11.69, -23.84, true},
  {"P7",   0.16,   6.63, true},
  {"P8",  -0.61,  13.12, true},
  {"P9",  -0.60,  22.90, true},
  {"P10", -7.00,  19.48, true},
  {"P11", 13.22,  15.04, true},
  {"P12", 12.51,  18.24, true},
};

const int SPIN_STEPS = 4;
const double SPIN_STEP_ANGLE = 2.0 * M_PI / SPIN_STEPS;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
geometry_msgs::msg::Pose::SharedPtr make_pose(
    double x, double y, double yaw)
{
  auto pose = std::make_shared<geometry_msgs::msg::Pose>();

  pose->position.x = x;
  pose->position.y = y;
  pose->position.z = 0.0;

  pose->orientation.z = std::sin(yaw / 2.0);
  pose->orientation.w = std::cos(yaw / 2.0);

  return pose;
}

bool wait_for_task(Navigator & navigator)
{
  while (rclcpp::ok() && !navigator.IsTaskComplete()) {
    // Navigator processes action callbacks internally.
  }

  if (!rclcpp::ok()) {
    return false;
  }

  return navigator.GetResult() ==
         rclcpp_action::ResultCode::SUCCEEDED;
}

bool go_to(
    Navigator & navigator,
    double x,
    double y,
    double yaw,
    const std::string & name)
{
  for (int attempt = 1; attempt <= 2 && rclcpp::ok(); attempt++) {
    RCLCPP_INFO(
        navigator.get_logger(),
        "Going to %s (%.2f, %.2f), attempt %d",
        name.c_str(), x, y, attempt);

    if (navigator.GoToPose(make_pose(x, y, yaw)) &&
        wait_for_task(navigator)) {
      RCLCPP_INFO(
          navigator.get_logger(),
          "Reached %s",
          name.c_str());
      return true;
    }

    if (!rclcpp::ok()) {
      return false;
    }

    RCLCPP_WARN(
        navigator.get_logger(),
        "Failed to reach %s; clearing costmaps",
        name.c_str());

    navigator.ClearAllCostmaps();
  }

  return false;
}

void look_around(
    Navigator & navigator,
    const std::string & name)
{
  RCLCPP_INFO(
      navigator.get_logger(),
      "Looking around at %s",
      name.c_str());

  for (int i = 0; i < SPIN_STEPS && rclcpp::ok(); i++) {
    if (!navigator.Spin(SPIN_STEP_ANGLE) ||
        !wait_for_task(navigator)) {
      RCLCPP_WARN(
          navigator.get_logger(),
          "Spin %d/%d failed at %s",
          i + 1,
          SPIN_STEPS,
          name.c_str());
      return;
    }
  }
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);

  auto navigator = std::make_shared<Navigator>(true, false);

  // Use simulation time.
  if (!navigator->get_parameter("use_sim_time").as_bool()) {
    navigator->set_parameter(
        rclcpp::Parameter("use_sim_time", true));
  }

  RCLCPP_INFO(
      navigator->get_logger(),
      "Warehouse navigation test starting.");

  RCLCPP_INFO(
      navigator->get_logger(),
      "Start pose: (%.2f, %.2f, %.2f)",
      START_X, START_Y, START_YAW);

  // Do not reset AMCL's pose during this test.
  // The warehouse launch already initializes AMCL.
  //
  // The original WaitUntilNav2Active() call is deliberately
  // bypassed because it was stuck waiting for initial pose.

  // Verify the Nav2 action servers are available.
  using NavigateToPose = nav2_msgs::action::NavigateToPose;
  using Spin = nav2_msgs::action::Spin;

  auto nav_client =
      rclcpp_action::create_client<NavigateToPose>(
          navigator, "navigate_to_pose");

  auto spin_client =
      rclcpp_action::create_client<Spin>(
          navigator, "spin");

  RCLCPP_INFO(
      navigator->get_logger(),
      "Waiting for Nav2 navigation action server...");

  while (rclcpp::ok() &&
         !nav_client->wait_for_action_server(
             std::chrono::seconds(2))) {
    RCLCPP_WARN(
        navigator->get_logger(),
        "Navigation action server not available yet.");
  }

  if (!rclcpp::ok()) {
    rclcpp::shutdown();
    return 1;
  }

  RCLCPP_INFO(
      navigator->get_logger(),
      "Waiting for Nav2 spin action server...");

  while (rclcpp::ok() &&
         !spin_client->wait_for_action_server(
             std::chrono::seconds(2))) {
    RCLCPP_WARN(
        navigator->get_logger(),
        "Spin action server not available yet.");
  }

  if (!rclcpp::ok()) {
    rclcpp::shutdown();
    return 1;
  }

  RCLCPP_INFO(
      navigator->get_logger(),
      "Nav2 action servers available. Starting waypoint test.");

  double prev_x = START_X;
  double prev_y = START_Y;
  int reached = 0;

  // Test the original nine warehouse waypoints.
  for (size_t i = 0;
       i < WAYPOINTS.size() && rclcpp::ok();
       i++) {
    const Waypoint & wp = WAYPOINTS[i];

    // No translation offset: use warehouse map coordinates.
    const double x = wp.x;
    const double y = wp.y;

    const double yaw =
        std::atan2(y - prev_y, x - prev_x);

    if (go_to(*navigator, x, y, yaw, wp.name)) {
      reached++;

      if (wp.spin) {
        look_around(*navigator, wp.name);
      }

      prev_x = x;
      prev_y = y;
    } else {
      RCLCPP_ERROR(
          navigator->get_logger(),
          "Skipping %s after repeated failures",
          wp.name.c_str());
    }
  }

  if (rclcpp::ok()) {
    RCLCPP_INFO(
        navigator->get_logger(),
        "Returning to warehouse starting pose.");

    go_to(
        *navigator,
        START_X,
        START_Y,
        START_YAW,
        "start pose");
  }

  RCLCPP_INFO(
      navigator->get_logger(),
      "Search finished: reached %d of %zu waypoints.",
      reached,
      WAYPOINTS.size());

  rclcpp::shutdown();
  return 0;
}

