#pragma once

// ORB_FAULT — внутреннее состояние для фатальной ошибки устройства.
enum OrbState { ORB_IDLE, ORB_LISTEN, ORB_THINK, ORB_SPEAK, ORB_FAULT };
