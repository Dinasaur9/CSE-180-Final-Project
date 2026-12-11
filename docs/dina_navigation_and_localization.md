# CSE 180 Final Project: Navigation, Detector Fixes and Person Localization

**Author:** Dina
**Covers:** Step 4 (waypoint navigation), detector fixes for Step 5, Step 6 (search node), and testing
**Main file:** `src/search/src/search.cpp`

---

## 1. Summary

| Part | What I did | Commit(s) |
|------|------------|-----------|
| Step 4: navigation | Created the `search` package that drives the robot through waypoints with the MRTP `Navigator`. Merged Matthew's 12 warehouse waypoints and tested them (12/12 reached). | `7b69d8c`, `9387ef7`, `efe2f46` |
| Step 5: detector fixes | Renamed the package to `detector` (the name the assignment asks for), made the confidence threshold a parameter set to 0.30, and reduced log spam. | `b47b126` |
| Step 6: search node | Added person localization to the search node: depth, pinhole model, TF2 to `map`, merging, RViz markers and the final printed list. | `e85a503` |
| Coverage and accuracy | Added 6 waypoints (M1, M2, W1, B1–B3) and weighted detections by distance (1/d²). | `e85a503`, `de62071` |
| Demo world fixes | The TA's demo world (`demo_world_Lab-02L.sdf`, 4 people) printed 4, 5 or 7 people depending on the run. Added a final 1.5 m merge of the confirmed list and 2 waypoints (W2, W3). Now 4/4 people found, all within 0.5 m. | Section 5–6 |
| Testing | Default world (2 people), a 5-person test with extra people that are partly hidden or in poorly covered areas, and the TA's demo world (4 people). | Results below |

---

## 2. Step 4: Waypoint navigation

The `search` node uses the MRTP `Navigator` class (`GoToPose`, `Spin`, `IsTaskComplete`, `GetResult`, `ClearAllCostmaps`).

For every waypoint:

1. `GoToPose(x, y, yaw)`, with yaw pointing in the direction of travel.
2. If it fails, it calls `ClearAllCostmaps()` and tries **once more**. If that also fails, it skips the waypoint, so one blocked spot does not stop the whole search.
3. When it arrives, it spins 360° in **4 steps of 90°** so the camera sees in every direction.

After the last waypoint the robot returns to the start pose **(2.12, −21.30, yaw 1.57)** and prints the list of people it found.

**Fix:** `WaitUntilNav2Active()` hung forever, because it waits for an initial pose that the warehouse launch file already sets. The node instead waits directly for the `navigate_to_pose` and `spin` action servers.

**Note:** the MRTP Navigator prints `[ERROR] Goal was achieved` on success. Despite the `[ERROR]` tag, this means the goal **was reached**.

### Waypoints (20, in visiting order)

![Waypoints](images/waypoints_20.png)

*Blue: the original 12 waypoints (P1–P12). Orange: the 8 waypoints I added. The light-blue circles show the 6 m range the detector can see (see Section 3). The grey line is the route. Red dots are the two default-world people; magenta dots D1–D4 are the four demo-world people.*

| # | Name | x | y | Why |
|---|------|---|---|-----|
| 1–3 | B1, B2, B3 | 3.00 / −4.50 / −12.00 | −23.00 | Bottom corridor: the far ends of the aisles were out of range of P1–P3 |
| 4–9 | P3, P2, P1, P4, P5, P6 | (original) | | Aisles, visited right to left after B3 so the robot does not backtrack |
| 10 | M1 | 9.00 | −1.50 | Middle band, right side (gap between P4 and P7) |
| 11 | M2 | −9.00 | −1.50 | Middle band, left side (gap between P3 and P7) |
| 12 | W3 | −11.50 | 0.50 | West end of the middle band, just south of the west-strip wall. It was 6.2 m from M2, at the edge of detector range |
| 13–16 | P7, P8, P9, P10 | (original) | | Center and top |
| 17 | W2 | −12.50 | 20.00 | Top-left corner. It was 7.5 m from P10, out of detector range |
| 18 | W1 | −12.50 | 12.00 | West strip. It is walled off, so no other waypoint can see into it |
| 19–20 | P11, P12 | (original) | | Top right |

---

## 3. Step 5: Detector fixes

The detector package (YOLO11n) was written by Freysell. I changed:

- **Package name** `person_detector` → `detector`, as the assignment specifies. Updated `setup.py`, `setup.cfg`, `package.xml` and `resource/detector`. Run it with `ros2 run detector detector_node`.
- **Confidence threshold**, set with the parameter `confidence_threshold`.
  - I first set it to 0.30: in early tests, people in full view at 3–6 m sometimes scored only 0.37–0.46 on the small 320×240 camera, and frames with no person scored at most 0.14.
  - Freysell later raised the default to **0.50** to cut false positives (commit `8b6aceb`).
  - All demo-world runs used **0.50**. People scored 0.50–0.93 there and all 4 were found, so 0.50 is the final value.
- **Rate limit** set with the parameter `max_rate_hz` (default 2 Hz). YOLO takes about 35 ms per frame on CPU.
- **Logging:** the node logs only frames where it found a person.
- The output header is copied from the input image. The search node needs the image **timestamp and frame** for TF2.

**Detection range:** people are detected reliably up to **about 6 m**. Nothing was detected at 7.5 m. This range sets the 6 m depth cutoff in the search node, and it set where I placed the new waypoints.

---

## 4. Step 6: Person localization (`PersonLocator` in `search.cpp`)

`PersonLocator` is a second node in the same program, running on **its own thread**. It keeps processing detections while the main thread waits on navigation.

| Subscribes to | Used for |
|---------------|----------|
| `/detections` (`vision_msgs/Detection2DArray`) | Person bounding boxes from the detector |
| `/rgbd_camera/depth_image` (32FC1, meters) | Distance to the person. The last 30 images are kept (~3 s) |
| `/rgbd_camera/camera_info` | Camera intrinsics fx, fy, cx, cy (fx = fy = 221.77, cx = 160, cy = 120) |
| TF2 `Buffer` and `TransformListener` | Camera frame → `map` |

**Publishes:** `/people_markers` (`visualization_msgs/MarkerArray`), once per second.

### Processing each detected person

1. **Matching depth image:** it uses the depth image whose timestamp is within 0.06 s of the detection's. Images arrive every 0.1 s.
2. **Depth = median** of the valid depth pixels in the **central part of the box** (40% of the width × 50% of the height).
   - The center avoids the wall or shelf behind the person, and the median ignores outliers.
   - Valid means finite and between 0.3 and 6.0 m. `+inf` means nothing is in range.
   - At least 5 valid pixels are required.
3. **Size filter:** the box's real height is `box_height_px × depth / fy`.
   - It must be **1.1–2.3 m**. Standing people measured 1.65–1.68 m; chairs are under 1 m.
   - The filter is skipped when the box touches the top or bottom of the image, because then the person is cut off.
4. **Pinhole model** (camera optical frame: x right, y down, z forward):
   `X = (u − cx)·d / fx`, `Y = (v − cy)·d / fy`, `Z = d`.
   The point is then pushed 0.15 m further along the viewing ray, because the depth camera measures the front of the body, not its center.
5. **TF2 to `map` at the image timestamp:** `tf_buffer->transform(point, "map", 0.3 s)`. The point's header holds the image's own stamp and frame (`oakd_rgb_camera_optical_frame`). This matters because the robot is usually spinning when the image is taken. Using the latest transform would put the person in the wrong place.
6. **Height filter:** the point must be **0.2–2.0 m above the floor**.
7. **Merge:**
   - If the point is within **M = 0.6 m** of a known person, it is the same person. That person's position is updated with a **weighted running average**: weight `w = 1/d²`, `x ← x + w(x_new − x)/W`.
   - Otherwise a new candidate is created.
   - Two estimates that drift within 0.6 m of each other are combined.
8. **Single detections are ignored:** a person must be seen **at least 2 times** to count.
9. **Final merge (1.5 m):** before printing, confirmed people less than **1.5 m** apart are combined, weighted by their 1/d² weights. Far views of one person can land 0.6–1.3 m apart because of the robot's position error, which made the demo world print 5 or 7 people. Live tracking still uses M = 0.6 m. The RViz markers show the same merged list.

**RViz markers:** confirmed people are shown as green cylinders labelled "Person N (detections)". Candidates seen only once are grey.

**Final output:** after the robot is back at the start, it prints:

```
================ PEOPLE FOUND ================
Person 1: x =   1.10, y =  -0.69  (17 detections)
Person 2: x = -11.89, y =  15.12  (21 detections)
Total: 2 people (0 single-detection candidates ignored)
Filtered out: 2 boxes with implausible size, 0 with implausible height above floor
```

All thresholds are ROS parameters: `merge_distance`, `final_merge_distance`, `min_detections`, `max_depth`, `body_radius`, `min_box_height`, `max_box_height`.

---

## 5. Problems found in testing and how I fixed them

| Problem | Cause | Fix |
|---------|-------|-----|
| Person 2 at (−12, 15) was missed | The west strip is walled off on the east and south. No waypoint could see into it | Added waypoint **W1** (−12.5, 12.0) |
| Chairs reported as people | They were seen from 7.6 m away, beyond the detector's reliable range | `max_depth` 6.0 m and the 1.1–2.3 m box-height filter |
| Person 2 reported **twice**, as (−11.62, 15.17) and (−11.99, 14.91) | The robot's own position error (AMCL): measured about **0.21 m and 2.6°** off in the west strip. A 2.6° heading error moves a person 6 m away by about 0.27 m, so far and near views did not land in the same place | `merge_close_people()`, plus weighting each detection by **1/d²** so close views count much more than far ones |
| A person at (−12, −21.5) was missed | The bottom ends of the aisles were more than 6 m from P1–P3 | Added **B1–B3** along the bottom corridor |
| Demo world printed **4, 5 or 7 people** on different runs and laptops | One person seen from two far-away spots landed 0.6–1.3 m apart (robot position error) and was counted twice. In one run, the "4" was really 2 real people each counted twice, and people 3 and 4 were never reached | **Final 1.5 m merge** of the confirmed list |
| Demo person 4 at (−13.3, 23.6) only seen from far away | The top-left corner was 7.5 m from P10, beyond the 6 m detector range | Added waypoint **W2** (−12.5, 20.0) |
| Demo person 2 at (−13.1, 3.2) was 0.72 m off, with only 2 detections | Only seen from M2, 6.2 m away | Added waypoint **W3** (−11.5, 0.5): 24 detections, 0.21 m error |
| Nav2 shut down mid-run and every later waypoint failed | The simulation was paused by pressing **space** in the Gazebo window, so Nav2 lost its heartbeat | Not a code bug. Do not click in Gazebo or press space during a run |

---

## 6. Test results (final code)

Error is measured as the straight-line (x, y) distance between the estimate and the true position from Gazebo.

### Test A: default world (2 people)

| Person | True (x, y) | Estimated (x, y) | Error | Detections |
|--------|-------------|------------------|-------|-----------|
| 1 (standing) | (1.00, −1.00) | (1.10, −0.69) | **0.33 m** | 17 |
| 2 (walking) | (−12.00, 15.00) | (−11.89, 15.12) | **0.16 m** | 21 |

- 18/18 waypoints reached and the robot returned to the start.
- **2/2 people found within 0.5 m. 0 false positives.**
- 2 boxes were rejected by the size filter.

Freysell's independent run (`freysell_test_01.txt`) agrees: errors of 0.33 m and 0.22 m, and 0 false positives.

### Test B: 5 people (3 extra people spawned)

The extra people were added with `gz service /world/warehouse/create` using the Fuel models *MaleVisitorOnPhone* and *Casual female*:

| Person | Situation | True (x, y) | Estimated (x, y) | Error |
|--------|-----------|-------------|------------------|-------|
| 1 | Default, standing | (1.00, −1.00) | (1.12, −0.66) | 0.36 m |
| 2 | Default, walled-off west strip | (−12.00, 15.00) | (−11.94, 15.19) | 0.20 m |
| 3 | Open area | (6.00, 2.00) | (6.03, 1.98) | 0.04 m |
| 4 | **Partly hidden** behind a shelf | (1.00, −3.00) | (0.98, −3.03) | 0.04 m |
| 5 | **Poorly covered** (far end of an aisle) | (−12.00, −21.50) | (−11.94, −21.31) | 0.20 m |

- 18/18 waypoints reached.
- **5/5 people found, each exactly once. 0 false positives.**

*Tests A and B were run with the earlier code: 18 waypoints, threshold 0.30, no final merge.*

**Test A rerun with the final code** (20 waypoints, threshold 0.50, final merge): 20/20 waypoints reached, **2/2 people found, no extras**.

| Person | True (x, y) | Estimated (x, y) | Error | Detections |
|--------|-------------|------------------|-------|-----------|
| 1 | (1.00, −1.00) | (1.10, −0.76) | **0.26 m** | 16 |
| 2 | (−12.00, 15.00) | (−11.95, 15.14) | **0.15 m** | 35 |

### Test C: TA demo world (`demo_world_Lab-02L.sdf`, 4 people + 2 extra chairs)

Final code: 20 waypoints, threshold 0.50, final 1.5 m merge.

| Person | True (x, y) | Estimated (x, y) | Error | Detections |
|--------|-------------|------------------|-------|-----------|
| 1 | (8.3, −23.0) | (8.41, −22.94) | **0.13 m** | 34 |
| 2 | (−13.1, 3.2) | (−13.30, 3.25) | **0.21 m** | 24 |
| 3 | (9.0, 15.2) | (8.81, 15.05) | **0.24 m** | 22 |
| 4 | (−13.3, 23.6) | (−13.25, 23.81) | **0.22 m** | 19 |

- 20/20 waypoints reached and the robot returned to the start.
- **4/4 people found within 0.5 m. 0 duplicates, 0 false positives** (the 2 extra chairs were not reported).

How the demo-world result changed with each fix:

| Run | Code | Printed | Real result |
|-----|------|---------|-------------|
| 1 | Before the fixes (simulation accidentally paused) | 4 | Only 2 real people, each counted twice. People 3 and 4 never reached |
| 2 | Before the fixes | 5 | All 4 found, plus a duplicate of person 4 |
| 3 | + final merge, + W2 | 4 | Correct count, but person 2 was 0.72 m off |
| 4 | + W3 (final code) | 4 | **All 4 within 0.5 m** |

---

## 7. Known limitations

- **Two people closer than 1.5 m** are reported as one person, because of the final merge. This is a trade-off: a smaller distance brings back the duplicates caused by AMCL error.
- People more than 6 m from every waypoint are not detected. The waypoints are placed so every open area is within 6 m of at least one stop.
- The accuracy depends on AMCL. A robot position error of about 0.2 m goes straight into every person estimate.

---

## 8. How to run

Each command runs in its own Ubuntu terminal:

```bash
# 1. Simulation (+ RViz)
source /opt/ros/jazzy/setup.bash
source ~/UCM/CSE-180-Final-Project/MRTP/MRTP/install/setup.bash
cd ~/UCM/CSE-180-Final-Project && source install/setup.bash
ros2 launch gazeboenvs tb4_warehouse.launch.py use_rviz:=True
#    For the TA demo world, add:  world:=<full path to>/demo_world_Lab-02L.sdf

# 2. Detector
source /opt/ros/jazzy/setup.bash
cd ~/UCM/CSE-180-Final-Project && source install/setup.bash
ros2 run detector detector_node --ros-args -p use_sim_time:=true

# 3. Search (start after Nav2 is up and the detector is loaded)
source /opt/ros/jazzy/setup.bash
source ~/UCM/CSE-180-Final-Project/MRTP/MRTP/install/setup.bash
cd ~/UCM/CSE-180-Final-Project && source install/setup.bash
ros2 run search search --ros-args -p use_sim_time:=true
```

To see the people in RViz, click **Add → By topic → `/people_markers` → MarkerArray**.
