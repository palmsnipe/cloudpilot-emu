import assert from 'assert';

import { deviceTypeUarmFromDeviceId, deviceTypeUarmToDeviceId } from '../bridge/mapping';
import { deviceDimensions, deviceName, engineType, hasDPad, nandSize, slotType } from '../helper/deviceProperties';
import { DeviceId } from '../model/DeviceId';
import { DeviceOrientation, combineOrientations, orientationFromPalm } from '../model/DeviceOrientation';
import { ScreenSize } from '../model/Dimensions';
import { SlotType } from '../model/SlotType';

describe('Zire 72 and Palm TX', () => {
    it('maps device identities and display geometry consistently', () => {
        for (const [device, type, name, screen, silk, nand] of [
            [DeviceId.zire72, 2, 'Zire 72', ScreenSize.screen320x320, 120, undefined],
            [DeviceId.tx, 3, 'Palm TX', ScreenSize.screen320x480, 0, 2112 * 64 * 1024],
        ] as const) {
            assert.equal(deviceTypeUarmFromDeviceId(device), type);
            assert.equal(deviceTypeUarmToDeviceId(type), device);
            assert.equal(deviceName(device), name);
            assert.equal(engineType(device), 'uarm');
            assert.equal(deviceDimensions(device).screenSize, screen);
            assert.equal(deviceDimensions(device).silkscreenHeight, silk);
            assert.equal(nandSize(device), nand);
            assert.equal(slotType(device), SlotType.sdcard);
            assert.equal(hasDPad(device), true);
        }
    });

    it('combines Palm TX rotation with the user-selected orientation', () => {
        assert.equal(orientationFromPalm(1), DeviceOrientation.portrait);
        assert.equal(orientationFromPalm(2), DeviceOrientation.landscape270);
        assert.equal(orientationFromPalm(3), DeviceOrientation.portrait180);
        assert.equal(orientationFromPalm(4), DeviceOrientation.landscape90);
        assert.equal(
            combineOrientations(DeviceOrientation.landscape90, orientationFromPalm(2)),
            DeviceOrientation.portrait,
        );
        assert.equal(
            combineOrientations(DeviceOrientation.portrait180, orientationFromPalm(2)),
            DeviceOrientation.landscape90,
        );
    });
});
