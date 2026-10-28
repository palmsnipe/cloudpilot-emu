/**
 * The four different orientation settings.
 */
export enum DeviceOrientation {
    portrait = 'portrait',
    landscape90 = 'landscape90',
    landscape270 = 'landscape270',
    portrait180 = 'portrait180',
}

const ORIENTATIONS = [
    DeviceOrientation.portrait,
    DeviceOrientation.landscape90,
    DeviceOrientation.portrait180,
    DeviceOrientation.landscape270,
];

export function combineOrientations(first: DeviceOrientation, second: DeviceOrientation): DeviceOrientation {
    return ORIENTATIONS[(ORIENTATIONS.indexOf(first) + ORIENTATIONS.indexOf(second)) % ORIENTATIONS.length];
}

// Palm's landscape values describe the physical device orientation. The
// canvas rotates in the opposite direction to keep the screen upright.
export function orientationFromPalm(value: number): DeviceOrientation {
    switch (value) {
        case 2:
            return DeviceOrientation.landscape270;
        case 3:
            return DeviceOrientation.portrait180;
        case 4:
            return DeviceOrientation.landscape90;
        default:
            return DeviceOrientation.portrait;
    }
}
