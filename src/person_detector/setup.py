from setuptools import find_packages, setup

package_name = 'person_detector'

setup(
    name=package_name,
    version='0.0.0',
    packages=find_packages(exclude=['test']),
    data_files=[
        (
            'share/ament_index/resource_index/packages',
            ['resource/' + package_name]
        ),
        (
            'share/' + package_name,
            ['package.xml']
        ),
        (
            'share/' + package_name + '/models',
            ['models/yolo11n.pt']
        ),
    ],
    install_requires=['setuptools'],
    zip_safe=True,
    maintainer='root',
    maintainer_email='fperezrugama@ucmerced.edu',
    description='ROS2 YOLO11n person detector for the warehouse robot',
    license='TODO: License declaration',
    extras_require={
        'test': [
            'pytest',
        ],
    },
        entry_points={
            'console_scripts': [
                'detector_node = person_detector.detector_node:main',
            ],
        },
)

