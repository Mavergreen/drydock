'use strict';

const { assert, assertEqual } = require('../harness');

module.exports = {
  name: 'screen',
  async run(t, ctx) {
    const { screen } = ctx.electron;

    t.check('primary display has a real size and scale', () => {
      const display = screen.getPrimaryDisplay();
      return assert(display.size.width > 0 && display.size.height > 0 && display.scaleFactor >= 1,
        `${display.size.width}x${display.size.height} @${display.scaleFactor}x`);
    });

    t.check('work area fits inside the display', () => {
      const display = screen.getPrimaryDisplay();
      return assert(
        display.workArea.height <= display.bounds.height &&
        display.workArea.width <= display.bounds.width,
        `work ${display.workArea.width}x${display.workArea.height} of ` +
        `${display.bounds.width}x${display.bounds.height}`);
    });

    t.check('every display carries an id and bounds', () => {
      const displays = screen.getAllDisplays();
      return assert(displays.length >= 1 && displays.every(
        (display) => typeof display.id === 'number' && display.bounds), `${displays.length} displays`);
    });

    t.check('cursor position is on screen', () => {
      const point = screen.getCursorScreenPoint();
      const bounds = screen.getPrimaryDisplay().bounds;
      return assert(
        typeof point.x === 'number' && typeof point.y === 'number' &&
        point.x >= bounds.x - 1 && point.y >= bounds.y - 1,
        `${Math.round(point.x)},${Math.round(point.y)}`);
    });

    t.check('nearest display to the origin is the primary one', () => assertEqual(
      screen.getDisplayNearestPoint({ x: 10, y: 10 }).id, screen.getPrimaryDisplay().id,
      'display id'));

    t.check('a rectangle matches a display', () => assert(
      typeof screen.getDisplayMatching({ x: 0, y: 0, width: 10, height: 10 }).id === 'number'));

    t.check('screen coordinates convert both ways', () => {
      const point = { x: 40, y: 50 };
      const dip = screen.screenToDipPoint(point);
      const back = screen.dipToScreenPoint(dip);
      return assert(Math.abs(back.x - point.x) < 1 && Math.abs(back.y - point.y) < 1,
        `${back.x},${back.y}`);
    });
  },
};
