// CSE180 Final Project -- search node
//
// 1. Navigation: visits 20 hardcoded waypoints in the warehouse map frame with
//    the MRTP Navigator, spins in place at each one, then returns to the start.
//    It waits for the Nav2 action servers directly instead of calling
//    WaitUntilNav2Active(), which hung waiting for the initial pose (AMCL is
//    already initialized by the launch file).
//
// 2. Person localization (PersonLocator node, runs on its own thread):
//    for every "person" box published by the detector on /detections
//      a) depth  = median of the valid depth pixels in the central part of the
//                  box, taken from the depth image with the same timestamp
//      b) pinhole: X = (u - cx) * d / fx,  Y = (v - cy) * d / fy,  Z = d
//                  (camera optical frame: x right, y down, z forward)
//      c) TF2:     optical frame -> map, using the transform AT THE IMAGE
//                  TIMESTAMP (the robot may be turning when the image is taken)
//      filters:    depth <= 6 m (measured detector range), real box height
//                  1.1-2.3 m (rejects chairs), center 0.2-2 m above floor
//      d) merge:   within MERGE_DISTANCE (0.6 m) of a known person -> same
//                  person, update its running average (weighted 1/d^2, since
//                  robot-pose errors grow with range); otherwise a new person.
//                  Estimates that drift within 0.6 m of each other are merged.
//                  People seen only once are ignored as likely false positives.
//                  The final list also combines confirmed people closer than
//                  final_merge_distance (1.5 m): far views of one person can
//                  land up to ~1.3 m apart due to the robot's pose error.
//    Results are published live as a MarkerArray on /people_markers and printed
//    when the robot is back at the start.
//
// Run with:  ros2 run search search --ros-args -p use_sim_time:=true

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "geometry_msgs/msg/point_stamped.hpp"
#include "geometry_msgs/msg/pose.hpp"
#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "nav2_msgs/action/spin.hpp"
#include "navigation/navigation.hpp"
#include "sensor_msgs/msg/camera_info.hpp"
#include "sensor_msgs/msg/image.hpp"
#include "tf2/exceptions.h"
#include "tf2_geometry_msgs/tf2_geometry_msgs.hpp"
#include "tf2_ros/buffer.h"
#include "tf2_ros/transform_listener.h"
#include "vision_msgs/msg/detection2_d_array.hpp"
#include "visualization_msgs/msg/marker_array.hpp"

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

const std::vector<Waypoint> WAYPOINTS =
{
  // Bottom corridor below the shelves: the far ends of the aisles (y < -18)
  // were out of range of P1-P3 (a person at (-12, -21.5) was missed).
  {"B1",   3.00, -23.00, true},
  {"B2",  -4.50, -23.00, true},
  {"B3", -12.00, -23.00, true},
  // Aisles, visited right to left after B3 to avoid backtracking.
  {"P3", -12.69, -11.82, true},
  {"P2",  -5.26, -11.83, true},
  {"P1",   2.13, -11.83, true},
  {"P4",  11.70, -11.84, true},
  {"P5",  11.69, -18.45, true},
  {"P6",  11.69, -23.84, true},
  {"M1",   9.00,  -1.50, true},   // middle band, right (gap between P4 and P7)
  {"M2",  -9.00,  -1.50, true},   // middle band, left  (gap between P3 and P7)
  {"W3", -11.50,   0.50, true},   // west end of the middle band, just south of
                                  // the west-strip wall: 6.2 m from M2, so a
                                  // person there (demo world: (-13.1, 3.2)) was
                                  // only seen at the edge of detector range
  {"P7",   0.16,   6.63, true},
  {"P8",  -0.61,  13.12, true},
  {"P9",  -0.60,  22.90, true},
  {"P10", -7.00,  19.48, true},
  {"W2", -12.50,  20.00, true},   // top-left corner: 7.5 m from P10, out of
                                  // detector range (demo-world person 4 at
                                  // (-13.3, 23.6) was only seen from far away)
  {"W1", -12.50,  12.00, true},   // west strip, walled off on the east/south:
                                  // not visible from any other waypoint
  {"P11", 13.22,  15.04, true},
  {"P12", 12.51,  18.24, true},
};

const int SPIN_STEPS = 4;
const double SPIN_STEP_ANGLE = 2.0 * M_PI / SPIN_STEPS;

// ---------------------------------------------------------------------------
// Person localization
// ---------------------------------------------------------------------------
struct Person
{
  double x;
  double y;
  int count;      // number of detections merged into this estimate
  double weight;  // sum of detection weights (1 / depth^2)
};

class PersonLocator : public rclcpp::Node
{
public:
  PersonLocator()
  : Node("person_locator",
      rclcpp::NodeOptions().parameter_overrides({{"use_sim_time", true}}))
  {
    merge_distance_ = declare_parameter("merge_distance", 0.6);
    min_detections_ = declare_parameter("min_detections", 2);
    // Measured detector range (step 5): reliable up to ~6 m. All false
    // positives seen in testing (chairs) came from views beyond 7.5 m.
    max_depth_ = declare_parameter("max_depth", 6.0);
    body_radius_ = declare_parameter("body_radius", 0.15);  // surface -> center
    // Real-world height of the bounding box (pixels * depth / fy). Standing
    // people measured 1.65-1.68 m; chairs/furniture are below ~1 m.
    min_box_height_ = declare_parameter("min_box_height", 1.1);
    max_box_height_ = declare_parameter("max_box_height", 2.3);
    // Final consolidation of the confirmed list. Far-away views of the same
    // person can land 0.6-1.3 m apart because of the robot's own pose error
    // (AMCL), which created duplicate people in the demo world.
    final_merge_distance_ = declare_parameter("final_merge_distance", 1.5);

    tf_buffer_ = std::make_shared<tf2_ros::Buffer>(get_clock());
    tf_listener_ = std::make_shared<tf2_ros::TransformListener>(*tf_buffer_);

    info_sub_ = create_subscription<sensor_msgs::msg::CameraInfo>(
      "/rgbd_camera/camera_info", rclcpp::SensorDataQoS(),
      [this](sensor_msgs::msg::CameraInfo::ConstSharedPtr msg) {
        std::lock_guard<std::mutex> lock(mutex_);
        fx_ = msg->k[0];
        fy_ = msg->k[4];
        cx_ = msg->k[2];
        cy_ = msg->k[5];
        have_info_ = true;
      });

    depth_sub_ = create_subscription<sensor_msgs::msg::Image>(
      "/rgbd_camera/depth_image", rclcpp::SensorDataQoS(),
      [this](sensor_msgs::msg::Image::ConstSharedPtr msg) {
        std::lock_guard<std::mutex> lock(mutex_);
        depth_images_.push_back(msg);
        if (depth_images_.size() > 30) {   // ~3 s at 10 Hz
          depth_images_.pop_front();
        }
      });

    det_sub_ = create_subscription<vision_msgs::msg::Detection2DArray>(
      "/detections", 10,
      std::bind(&PersonLocator::detections_callback, this, std::placeholders::_1));

    marker_pub_ = create_publisher<visualization_msgs::msg::MarkerArray>(
      "/people_markers", 10);
    marker_timer_ = create_wall_timer(
      std::chrono::seconds(1), std::bind(&PersonLocator::publish_markers, this));

    RCLCPP_INFO(get_logger(),
      "Person locator ready (merge %.2f m, min %d detections, max depth %.1f m, "
      "box height %.1f-%.1f m)",
      merge_distance_, min_detections_, max_depth_, min_box_height_, max_box_height_);
  }

  // Prints the final list: people seen at least min_detections_ times, with
  // confirmed estimates closer than final_merge_distance_ combined.
  void print_results()
  {
    std::lock_guard<std::mutex> lock(mutex_);
    int ignored = 0;
    for (const auto & p : people_) {
      if (p.count < min_detections_) {
        ignored++;
      }
    }
    const auto final_list = final_people();
    int found = 0;
    RCLCPP_INFO(get_logger(), "================ PEOPLE FOUND ================");
    for (const auto & p : final_list) {
      found++;
      RCLCPP_INFO(get_logger(), "Person %d: x = %6.2f, y = %6.2f  (%d detections)",
        found, p.x, p.y, p.count);
    }
    RCLCPP_INFO(get_logger(), "Total: %d people (%d single-detection candidates ignored)",
      found, ignored);
    RCLCPP_INFO(get_logger(), "Filtered out: %d boxes with implausible size, "
      "%d with implausible height above floor", rejected_size_, rejected_height_);
    RCLCPP_INFO(get_logger(), "==============================================");
  }

private:
  void detections_callback(vision_msgs::msg::Detection2DArray::ConstSharedPtr msg)
  {
    if (msg->detections.empty()) {
      return;
    }

    sensor_msgs::msg::Image::ConstSharedPtr depth;
    double fx, fy, cx, cy;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!have_info_) {
        RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 5000, "No camera_info yet");
        return;
      }
      fx = fx_; fy = fy_; cx = cx_; cy = cy_;
      depth = find_depth(msg->header.stamp);
    }
    if (!depth) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 5000,
        "No depth image matching detection timestamp");
      return;
    }

    for (const auto & det : msg->detections) {
      const double u = det.bbox.center.position.x;
      const double v = det.bbox.center.position.y;

      // a) robust depth inside the box
      double d;
      if (!median_depth(*depth, u, v, det.bbox.size_x, det.bbox.size_y, d)) {
        continue;
      }

      // Size check: real height of the box. Skipped when the box touches the
      // top/bottom image border, since then the person is cut off.
      const double box_height = det.bbox.size_y * d / fy;
      const bool cut_off = (v - det.bbox.size_y / 2.0) <= 2.0 ||
        (v + det.bbox.size_y / 2.0) >= static_cast<double>(depth->height) - 2.0;
      if (!cut_off && (box_height < min_box_height_ || box_height > max_box_height_)) {
        std::lock_guard<std::mutex> lock(mutex_);
        rejected_size_++;
        RCLCPP_DEBUG(get_logger(), "Rejected box %.2f m tall at %.2f m", box_height, d);
        continue;
      }

      // b) pinhole model -> 3D point in the camera optical frame
      double X = (u - cx) * d / fx;
      double Y = (v - cy) * d / fy;
      double Z = d;

      // The depth hits the front of the body; push the point back along the
      // viewing ray by about the body radius to estimate the person's center.
      const double range = std::sqrt(X * X + Y * Y + Z * Z);
      const double scale = (range + body_radius_) / range;
      X *= scale; Y *= scale; Z *= scale;

      geometry_msgs::msg::PointStamped p_cam;
      p_cam.header = msg->header;   // optical frame + image timestamp
      p_cam.point.x = X;
      p_cam.point.y = Y;
      p_cam.point.z = Z;

      // c) transform into map at the image timestamp
      geometry_msgs::msg::PointStamped p_map;
      try {
        p_map = tf_buffer_->transform(p_cam, "map", tf2::durationFromSec(0.3));
      } catch (const tf2::TransformException & ex) {
        RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 5000,
          "TF to map failed: %s", ex.what());
        continue;
      }

      // Sanity check: a person's torso is between ~0.2 m and ~2 m above floor.
      if (p_map.point.z < 0.2 || p_map.point.z > 2.0) {
        std::lock_guard<std::mutex> lock(mutex_);
        rejected_height_++;
        RCLCPP_DEBUG(get_logger(), "Rejected detection at height %.2f m", p_map.point.z);
        continue;
      }

      // d) merge with known people
      add_observation(p_map.point.x, p_map.point.y, d,
        det.results.empty() ? 0.0 : det.results[0].hypothesis.score);
    }
  }

  // Depth image whose stamp matches the detection's (same camera frame time).
  sensor_msgs::msg::Image::ConstSharedPtr find_depth(const rclcpp::Time & stamp)
  {
    sensor_msgs::msg::Image::ConstSharedPtr best;
    double best_dt = 0.06;   // images come every 0.1 s
    for (const auto & img : depth_images_) {
      const double dt = std::fabs((rclcpp::Time(img->header.stamp) - stamp).seconds());
      if (dt < best_dt) {
        best_dt = dt;
        best = img;
      }
    }
    return best;
  }

  // Median of valid depth pixels in the central part of the bounding box
  // (central 40% of the width, 50% of the height), so that pixels on the
  // wall or shelf behind the person are mostly excluded.
  bool median_depth(const sensor_msgs::msg::Image & img, double u, double v,
    double w, double h, double & out)
  {
    if (img.encoding != "32FC1") {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 5000,
        "Unexpected depth encoding %s", img.encoding.c_str());
      return false;
    }
    const int u0 = std::max(0, static_cast<int>(u - 0.2 * w));
    const int u1 = std::min(static_cast<int>(img.width) - 1, static_cast<int>(u + 0.2 * w));
    const int v0 = std::max(0, static_cast<int>(v - 0.25 * h));
    const int v1 = std::min(static_cast<int>(img.height) - 1, static_cast<int>(v + 0.25 * h));

    std::vector<float> values;
    for (int r = v0; r <= v1; r++) {
      const float * row = reinterpret_cast<const float *>(&img.data[r * img.step]);
      for (int c = u0; c <= u1; c++) {
        const float z = row[c];
        // +inf = nothing in range; camera near clip is 0.3 m
        if (std::isfinite(z) && z >= 0.3f && z <= max_depth_) {
          values.push_back(z);
        }
      }
    }
    if (values.size() < 5) {
      return false;
    }
    auto mid = values.begin() + values.size() / 2;
    std::nth_element(values.begin(), mid, values.end());
    out = *mid;
    return true;
  }

  static double observation_weight(double depth)
  {
    const double d = std::max(depth, 0.5);
    return 1.0 / (d * d);
  }

  void add_observation(double x, double y, double depth, double score)
  {
    std::lock_guard<std::mutex> lock(mutex_);

    // nearest known person (2D distance on the map)
    Person * nearest = nullptr;
    double nearest_dist = merge_distance_;
    for (auto & p : people_) {
      const double dist = std::hypot(p.x - x, p.y - y);
      if (dist < nearest_dist) {
        nearest_dist = dist;
        nearest = &p;
      }
    }

    if (nearest) {
      // running average of all detections of this person
      // Weighted running average. The robot's own pose error (AMCL, measured
      // ~0.2 m and ~2.6 deg in testing) moves an estimate by more the farther
      // away the person is, so close views get more weight: w = 1 / d^2.
      const double w = observation_weight(depth);
      nearest->count++;
      nearest->weight += w;
      nearest->x += w * (x - nearest->x) / nearest->weight;
      nearest->y += w * (y - nearest->y) / nearest->weight;
      if (nearest->count == min_detections_) {
        RCLCPP_INFO(get_logger(), "Confirmed person at (%.2f, %.2f)", nearest->x, nearest->y);
      }
    } else {
      people_.push_back({x, y, 1, observation_weight(depth)});
      RCLCPP_INFO(get_logger(),
        "New candidate at (%.2f, %.2f), depth %.2f m, confidence %.2f",
        x, y, depth, score);
    }

    merge_close_people();
  }

  // Running averages drift as more views come in, so two entries created for
  // the same person (e.g. first seen from far away, then close up) can end up
  // closer than merge_distance_. Combine such pairs with a count-weighted
  // average. Caller must hold mutex_.
  void merge_close_people()
  {
    bool merged = true;
    while (merged) {
      merged = false;
      for (size_t i = 0; i < people_.size() && !merged; i++) {
        for (size_t j = i + 1; j < people_.size() && !merged; j++) {
          Person & a = people_[i];
          const Person & b = people_[j];
          if (std::hypot(a.x - b.x, a.y - b.y) < merge_distance_) {
            const double wsum = a.weight + b.weight;
            a.x = (a.x * a.weight + b.x * b.weight) / wsum;
            a.y = (a.y * a.weight + b.y * b.weight) / wsum;
            a.weight = wsum;
            a.count += b.count;
            RCLCPP_INFO(get_logger(), "Merged two estimates into (%.2f, %.2f), %d detections",
              a.x, a.y, a.count);
            people_.erase(people_.begin() + j);
            merged = true;
          }
        }
      }
    }
  }

  // Confirmed people, with estimates closer than final_merge_distance_
  // combined (weighted by their 1/d^2 weights). Caller must hold mutex_.
  std::vector<Person> final_people() const
  {
    std::vector<Person> list;
    for (const auto & p : people_) {
      if (p.count >= min_detections_) {
        list.push_back(p);
      }
    }
    bool merged = true;
    while (merged) {
      merged = false;
      for (size_t i = 0; i < list.size() && !merged; i++) {
        for (size_t j = i + 1; j < list.size() && !merged; j++) {
          if (std::hypot(list[i].x - list[j].x, list[i].y - list[j].y) < final_merge_distance_) {
            const double wsum = list[i].weight + list[j].weight;
            list[i].x = (list[i].x * list[i].weight + list[j].x * list[j].weight) / wsum;
            list[i].y = (list[i].y * list[i].weight + list[j].y * list[j].weight) / wsum;
            list[i].weight = wsum;
            list[i].count += list[j].count;
            list.erase(list.begin() + j);
            merged = true;
          }
        }
      }
    }
    return list;
  }

  void publish_markers()
  {
    visualization_msgs::msg::MarkerArray array;

    visualization_msgs::msg::Marker clear;
    clear.action = visualization_msgs::msg::Marker::DELETEALL;
    array.markers.push_back(clear);

    std::lock_guard<std::mutex> lock(mutex_);
    // Confirmed people (consolidated, same list as the printout) in green,
    // single-detection candidates in gray.
    std::vector<Person> shown = final_people();
    for (const auto & p : people_) {
      if (p.count < min_detections_) {
        shown.push_back(p);
      }
    }
    int id = 0;
    int number = 0;
    for (const auto & p : shown) {
      const bool confirmed = p.count >= min_detections_;

      visualization_msgs::msg::Marker body;
      body.header.frame_id = "map";
      body.header.stamp = now();
      body.ns = "people";
      body.id = id++;
      body.type = visualization_msgs::msg::Marker::CYLINDER;
      body.action = visualization_msgs::msg::Marker::ADD;
      body.pose.position.x = p.x;
      body.pose.position.y = p.y;
      body.pose.position.z = 0.9;
      body.pose.orientation.w = 1.0;
      body.scale.x = 0.5;
      body.scale.y = 0.5;
      body.scale.z = 1.8;
      body.color.r = confirmed ? 0.1f : 0.6f;
      body.color.g = confirmed ? 0.9f : 0.6f;
      body.color.b = confirmed ? 0.1f : 0.6f;
      body.color.a = confirmed ? 0.8f : 0.3f;
      array.markers.push_back(body);

      if (confirmed) {
        visualization_msgs::msg::Marker label = body;
        label.id = id++;
        label.type = visualization_msgs::msg::Marker::TEXT_VIEW_FACING;
        label.pose.position.z = 2.1;
        label.scale.z = 0.4;
        label.color.r = label.color.g = label.color.b = label.color.a = 1.0f;
        char text[64];
        std::snprintf(text, sizeof(text), "Person %d (%d)", ++number, p.count);
        label.text = text;
        array.markers.push_back(label);
      }
    }
    marker_pub_->publish(array);
  }

  double merge_distance_;
  int min_detections_;
  double max_depth_;
  double body_radius_;
  double min_box_height_;
  double max_box_height_;
  double final_merge_distance_;
  int rejected_size_ = 0;
  int rejected_height_ = 0;

  std::shared_ptr<tf2_ros::Buffer> tf_buffer_;
  std::shared_ptr<tf2_ros::TransformListener> tf_listener_;

  rclcpp::Subscription<sensor_msgs::msg::CameraInfo>::SharedPtr info_sub_;
  rclcpp::Subscription<sensor_msgs::msg::Image>::SharedPtr depth_sub_;
  rclcpp::Subscription<vision_msgs::msg::Detection2DArray>::SharedPtr det_sub_;
  rclcpp::Publisher<visualization_msgs::msg::MarkerArray>::SharedPtr marker_pub_;
  rclcpp::TimerBase::SharedPtr marker_timer_;

  std::mutex mutex_;
  bool have_info_ = false;
  double fx_ = 0.0, fy_ = 0.0, cx_ = 0.0, cy_ = 0.0;
  std::deque<sensor_msgs::msg::Image::ConstSharedPtr> depth_images_;
  std::vector<Person> people_;
};

// ---------------------------------------------------------------------------
// Navigation helpers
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
    // Navigator processes action callbacks internally; the PersonLocator
    // keeps processing detections on its own executor thread meanwhile.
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

  // Person localization runs on its own thread so detections keep being
  // processed while the main thread blocks on navigation tasks.
  auto locator = std::make_shared<PersonLocator>();
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(locator);
  std::thread locator_thread([&executor]() { executor.spin(); });

  RCLCPP_INFO(
      navigator->get_logger(),
      "Warehouse search starting. Start pose: (%.2f, %.2f, %.2f)",
      START_X, START_Y, START_YAW);

  // AMCL is initialized by the warehouse launch file, so we do not publish an
  // initial pose. WaitUntilNav2Active() is bypassed because it hung waiting
  // for the initial pose; we wait for the action servers we need instead.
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

  double prev_x = START_X;
  double prev_y = START_Y;
  int reached = 0;

  for (size_t i = 0;
       i < WAYPOINTS.size() && rclcpp::ok();
       i++) {
    const Waypoint & wp = WAYPOINTS[i];

    // Arrive facing the direction of travel.
    const double yaw =
        std::atan2(wp.y - prev_y, wp.x - prev_x);

    if (go_to(*navigator, wp.x, wp.y, yaw, wp.name)) {
      reached++;

      if (wp.spin) {
        look_around(*navigator, wp.name);
      }

      prev_x = wp.x;
      prev_y = wp.y;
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

  locator->print_results();

  executor.cancel();
  locator_thread.join();
  rclcpp::shutdown();
  return 0;
}
