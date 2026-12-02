
#!/usr/bin/env python3

import time
from pathlib import Path

import rclpy
from rclpy.node import Node
from rclpy.qos import qos_profile_sensor_data

from sensor_msgs.msg import Image
from vision_msgs.msg import (
    Detection2D,
    Detection2DArray,
    ObjectHypothesisWithPose,
)

from ament_index_python.packages import get_package_share_directory
from cv_bridge import CvBridge
from ultralytics import YOLO


class PersonDetector(Node):

    def __init__(self):
        super().__init__('detector')

        # Detection settings (override with --ros-args -p name:=value).
        # Threshold 0.30: measured in the warehouse sim, a fully visible
        # person scores 0.37-0.46 at 3-6 m (320x240 camera), so 0.50 missed
        # them; frames with no person scored <= 0.14 for class "person".
        self.confidence_threshold = self.declare_parameter(
            'confidence_threshold', 0.30).value
        max_rate_hz = self.declare_parameter('max_rate_hz', 2.0).value
        self.inference_interval = 1.0 / max_rate_hz
        self.last_inference_time = -float('inf')

        self.bridge = CvBridge()

        # Load the pretrained YOLO11n model.
        package_share = Path(
            get_package_share_directory('detector')
        )

        model_path = package_share / 'models' / 'yolo11n.pt'

        self.get_logger().info(f'Loading YOLO model: {model_path}')

        self.model = YOLO(str(model_path))

        self.get_logger().info('YOLO11n model loaded successfully')

        # Publish detected people.
        self.detection_publisher = self.create_publisher(
            Detection2DArray,
            '/detections',
            10
        )

        # Subscribe to the warehouse RGB camera.
        self.image_subscriber = self.create_subscription(
            Image,
            '/rgbd_camera/image',
            self.image_callback,
            qos_profile_sensor_data
        )

        self.get_logger().info(
            'Subscribed to /rgbd_camera/image; publishing /detections '
            f'(threshold {self.confidence_threshold:.2f}, '
            f'max {1.0 / self.inference_interval:.1f} Hz)'
        )

    def image_callback(self, msg):

        # Limit inference to approximately 2 FPS.
        current_time = time.monotonic()

        if (
            current_time - self.last_inference_time
            < self.inference_interval
        ):
            return

        self.last_inference_time = current_time

        # Convert the ROS2 RGB image into an OpenCV BGR image.
        try:
            image = self.bridge.imgmsg_to_cv2(
                msg,
                desired_encoding='bgr8'
            )
        except Exception as exc:
            self.get_logger().error(
                f'Image conversion failed: {exc}'
            )
            return

        # Run YOLO inference.
        try:
            results = self.model.predict(
                source=image,
                conf=self.confidence_threshold,
                classes=[0],  # COCO class 0 = person
                device='cpu',
                verbose=False
            )
        except Exception as exc:
            self.get_logger().error(
                f'YOLO inference failed: {exc}'
            )
            return

        # Prepare the output message.
        detection_array = Detection2DArray()

        # Preserve the original camera timestamp and frame.
        detection_array.header = msg.header

        # Convert YOLO detections to ROS2 detections.
        for result in results:

            for box in result.boxes:

                confidence = float(box.conf.item())
                class_id = int(box.cls.item())

                if class_id != 0:
                    continue

                if confidence < self.confidence_threshold:
                    continue

                x1, y1, x2, y2 = [
                    float(value)
                    for value in box.xyxy[0].tolist()
                ]

                detection = Detection2D()
                detection.header = msg.header

                # Bounding box center.
                detection.bbox.center.position.x = (x1 + x2) / 2.0
                detection.bbox.center.position.y = (y1 + y2) / 2.0
                detection.bbox.center.theta = 0.0

                # Bounding box dimensions in pixels.
                detection.bbox.size_x = x2 - x1
                detection.bbox.size_y = y2 - y1

                # Class label and confidence.
                hypothesis = ObjectHypothesisWithPose()
                hypothesis.hypothesis.class_id = 'person'
                hypothesis.hypothesis.score = confidence

                detection.results.append(hypothesis)
                detection_array.detections.append(detection)

        # Publish even if no people were detected.
        self.detection_publisher.publish(detection_array)

        # Only log frames that contain people, to keep the terminal readable.
        if detection_array.detections:
            scores = ', '.join(
                f'{d.results[0].hypothesis.score:.2f}'
                for d in detection_array.detections
            )
            self.get_logger().info(
                f'Detected {len(detection_array.detections)} '
                f'person(s), confidence: {scores}'
            )


def main(args=None):
    rclpy.init(args=args)

    node = PersonDetector()

    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        node.get_logger().info('Stopping person detector...')
    finally:
        node.destroy_node()

        if rclpy.ok():
            rclpy.shutdown()


if __name__ == '__main__':
    main()
