
#!/usr/bin/env python3

import rclpy
from rclpy.node import Node
from rclpy.qos import qos_profile_sensor_data

from sensor_msgs.msg import Image
from ament_index_python.packages import get_package_share_directory

from pathlib import Path
from ultralytics import YOLO


class PersonDetector(Node):

    def __init__(self):
        super().__init__('person_detector')

        # Locate the pretrained YOLO11n model.
        package_share = Path(
            get_package_share_directory('person_detector')
        )

        model_path = package_share / 'models' / 'yolo11n.pt'

        self.get_logger().info(f'Loading YOLO model: {model_path}')

        self.model = YOLO(str(model_path))

        self.get_logger().info('YOLO11n model loaded successfully')

        # Subscribe to the robot's RGB camera.
        self.image_subscriber = self.create_subscription(
            Image,
            '/rgbd_camera/image',
            self.image_callback,
            qos_profile_sensor_data
        )

        self.get_logger().info(
            'Person detector subscribed to /rgbd_camera/image'
        )

    def image_callback(self, msg):
        self.get_logger().info(
            f'Received image: {msg.width}x{msg.height}, '
            f'encoding={msg.encoding}'
        )


def main(args=None):
    rclpy.init(args=args)

    node = PersonDetector()

    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == '__main__':
    main()
