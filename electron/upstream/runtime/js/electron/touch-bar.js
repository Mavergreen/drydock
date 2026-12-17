'use strict';

// TouchBar. No Mac that runs this OS has the hardware, so a bar has nowhere to
// appear; the item tree is still built and kept so that an app reading back its
// own items, changing a label, or swapping the bar on a window behaves the way
// it would anywhere else.

const { EventEmitter } = require('events');

// Items notify their bar when a property changes, which is what drives a
// redraw on hardware that has one.
function makeItem(type, properties, mutable) {
  const item = new EventEmitter();
  item.type = type;
  item.child = null;
  for (const key of Object.keys(properties || {})) {
    if (mutable.includes(key)) {
      let value = properties[key];
      Object.defineProperty(item, key, {
        enumerable: true,
        get: () => value,
        set: (next) => { value = next; item.emit('change', key, next); },
      });
    } else {
      item[key] = properties[key];
    }
  }
  return item;
}

class TouchBar extends EventEmitter {
  constructor(options = {}) {
    super();
    this.items = options.items || [];
    this.escapeItem = options.escapeItem || null;
    for (const item of this.items)
      if (item && typeof item.on === 'function') item.on('change', () => this.emit('change'));
  }
}

TouchBar.TouchBarButton = class TouchBarButton {
  constructor(options = {}) { return makeItem('button', options, ['label', 'backgroundColor', 'icon', 'enabled']); }
};
TouchBar.TouchBarLabel = class TouchBarLabel {
  constructor(options = {}) { return makeItem('label', options, ['label', 'textColor']); }
};
TouchBar.TouchBarColorPicker = class TouchBarColorPicker {
  constructor(options = {}) { return makeItem('colorPicker', options, ['availableColors', 'selectedColor']); }
};
TouchBar.TouchBarSlider = class TouchBarSlider {
  constructor(options = {}) { return makeItem('slider', options, ['label', 'value', 'minValue', 'maxValue']); }
};
TouchBar.TouchBarSpacer = class TouchBarSpacer {
  constructor(options = {}) { return makeItem('spacer', options, []); }
};
TouchBar.TouchBarSegmentedControl = class TouchBarSegmentedControl {
  constructor(options = {}) {
    return makeItem('segmentedControl', options, ['segments', 'selectedIndex', 'mode']);
  }
};
TouchBar.TouchBarPopover = class TouchBarPopover {
  constructor(options = {}) { return makeItem('popover', options, ['label', 'icon']); }
};
TouchBar.TouchBarGroup = class TouchBarGroup {
  constructor(options = {}) { return makeItem('group', options, []); }
};
TouchBar.TouchBarScrubber = class TouchBarScrubber {
  constructor(options = {}) { return makeItem('scrubber', options, ['items', 'selectedStyle', 'mode']); }
};
TouchBar.TouchBarOtherItemsProxy = class TouchBarOtherItemsProxy {
  constructor() { return makeItem('otherItemsProxy', {}, []); }
};

module.exports = { TouchBar };
