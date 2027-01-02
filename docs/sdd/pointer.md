# Portable pointer preferences

Resolve pointer.toml beside the normal appearance file, independently of
appearance path overrides and keyboard navigation. Version 1 has a devices
array. A hardware name, numeric vendor and product pair and touchpad flag
identify a record. Identical hardware can share a native target. The shared
flag records consent for that case. An optional swayIdentifier preserves the exact IPC identifier across logins. Zero IDs remain meaningful for internal
devices. Missing names and duplicate records are invalid.

```toml
version = 1
devices = [{ name = "Example", vendor = 1, product = 2, touchpad = true, shared = false, pointerSpeed = 0.25, tap = true }]
```

Omit unmanaged fields. Use booleans for leftHanded, naturalScroll, tap,
tapAndDrag, dragLock, disableWhileTyping and threeFingerDrag. pointerSpeed
ranges from −1 to 1 and scrollFactor from 0.1 to 3. accelProfile accepts
adaptive or flat, scrollMethod accepts twofinger or edge, and clickMethod
accepts buttonAreas or clickfinger. Reset removes a row. Stage the collection
as one conflict unit and conditionally restore the captured revision on failure.
Tests cover sparse round trips, boundaries, races and reset.
