// GameProfile for Diablo III: Eternal Collection 2.7.7.92380 (v1441792, Switch 1 NVN1)
import { KeySpec } from '../components/Controls/KeySpec';
import { Choice, SettingOption, Preset } from '../components/Settings/SettingTypes';

export class GameProfile {
  static readonly title: string = '暗黑破坏神3';
  static readonly short: string = '暗黑3';
  static readonly version: string = '2.7.7';
  static readonly accent: string = '#C92A2A';
  static readonly accent2: string = '#E6A23C';
  static readonly dataDir: string = 'game-d3';
  static readonly seed: string = 'android/shaders/d31441792/seed.vkpack';
  static readonly firstBoot: string = '第一次启动会校验约 16 GB 游戏数据，大约 2-3 分钟；之后启动会快很多。';
  static readonly saveSlot: string = '';
  static readonly saveMarkers: string[] = [];
  static readonly saveExample: string = '';
  static readonly saveZip: string = 'Diablo3 saves';
  static readonly stickLabels: string[] = ['移动', '翻滚'];
  static readonly swipeLook: boolean = false;
  static readonly layoutName: string = '暗黑3';
  static readonly customStickY: number = 0.79;
  static readonly sceneFps: number = 60;
  static readonly sceneKeyThread: string = 'render|totk-walk|logic|totk-walk';
}

export const ACTION_KEYS: KeySpec[] = [
  new KeySpec('锁定 ZL', '', 256, 0.055, 0.12, 1, '#8A94A6'),
  new KeySpec('喝药 L', '', 64, 0.14, 0.12, 1, '#E5483B'),
  new KeySpec('上', 'dpad_up', 8192, 0.13, 0.30, 0.9),
  new KeySpec('左', 'dpad_left', 4096, 0.06, 0.42, 0.9),
  new KeySpec('回城', 'dpad_right', 16384, 0.20, 0.42, 0.9),
  new KeySpec('地图', 'dpad_down', 32768, 0.13, 0.54, 0.9),
  new KeySpec('L3', '', 16, 0.29, 0.92, 0.8),
  new KeySpec('R3', '', 32, 0.70, 0.92, 0.8),
  new KeySpec('技6 ZR', '', 512, 0.86, 0.17, 1, '#8A94A6'),
  new KeySpec('技5 R', '', 128, 0.945, 0.17, 1, '#8A94A6'),
  new KeySpec('技3 X', '', 4, 0.86, 0.36, 1, '#5B8CFF'),
  new KeySpec('技4 Y', '', 8, 0.775, 0.52, 1, '#35D07F'),
  new KeySpec('技1 A', '', 1, 0.945, 0.52, 1, '#FF5D6C'),
  new KeySpec('技2 B', '', 2, 0.86, 0.68, 1, '#FFC53D'),
  new KeySpec('背包 −', '', 2048, 0.39, 0.085, 0.75, '', 1.12),
  new KeySpec('菜单 +', '', 1024, 0.61, 0.085, 0.75, '', 1.12),
];

export const HIDDEN_SETTINGS: string[] = ['render_res', 'aspect', 'bc_half', 'console_mode', 'frame_gen',
  'far_clamp', 'shadow_cascades', 'point_shadows', 'shadows', 'gyro'];

export const SETTING_OVERRIDES: SettingOption[] = [
  new SettingOption('fps_cap', '性能', '游戏帧率', '60', [new Choice('60', '60')],
    '固定 60：暗黑破坏神3 原生按 60 Hz 驱动帧率'),
  new SettingOption('bc_etc', '渲染', 'BC 贴图转 ETC2', 'fast',
    [new Choice('fast', '快'), new Choice('quality', '高质量')],
    '鸿蒙 GPU 没有 BC 格式：上传时把 BC 颜色贴图实时转成 ETC2，保持压缩级显存和带宽'),
  new SettingOption('upscaler', '画质', '超分辨率', 'sgsr',
    [new Choice('off', '关'), new Choice('fsr', 'FSR'), new Choice('sgsr', 'SGSR')],
    '把游戏画面放大到屏幕原生分辨率；SGSR 比 FSR 更省电省 GPU'),
  new SettingOption('aa', '画质', '抗锯齿', 'fxaa',
    [new Choice('fxaa', '游戏自带'), new Choice('smaa', '叠加 SMAA')],
    '游戏自带：不加处理；叠加 SMAA：在超分前叠加一层 SMAA'),
  new SettingOption('output_res', '画面', '输出分辨率', 'native',
    [new Choice('1280', '1280'), new Choice('1920', '1920'), new Choice('native', '屏幕原生')],
    '只在“超分辨率”为“关”时生效'),
  new SettingOption('touch_layout', '操作', '触屏按键布局', 'custom',
    [new Choice('custom', GameProfile.layoutName), new Choice('standard', '标准手柄')],
    '暗黑3：标注技能键、喝药、背包、地图和回城；标准手柄：Switch 原样按键'),
  new SettingOption('game_language', '操作', '游戏语言', 'zh-Hans',
    [new Choice('zh-Hans', '简体中文'), new Choice('en-US', 'English')],
    '默认启用简体中文语言包（含简中文本与中文语音）'),
];

export const GAME_PRESETS: Preset[] = [
  new Preset('流畅', '不超分 · 输出 1920 · 游戏自带抗锯齿', ['upscaler', 'output_res', 'aa', 'bc_etc'],
    ['off', '1920', 'fxaa', 'fast']),
  new Preset('均衡', 'SGSR 超分 · 游戏自带抗锯齿', ['upscaler', 'aa', 'bc_etc'], ['sgsr', 'fxaa', 'fast']),
  new Preset('画质', 'FSR 超分 · 叠加 SMAA · 高质量 ETC2', ['upscaler', 'aa', 'bc_etc'], ['fsr', 'smaa', 'quality']),
];

export const TIPS: string[] = [
  '游戏中点屏幕顶部中间的小标签（或用返回手势）打开游戏菜单',
  '左摇杆移动，右侧 A/B/X/Y/R/ZR 放技能，L 键喝药，右摇杆翻滚',
  '单人离线游玩：启动时提示无法连接战网属于正常现象，直接开始游戏即可',
  '每次开始游戏前都会自动备份存档，在“存档”页可以随时恢复',
  '已加载简体中文语言包（AOC 00B），支持简中界面与中文配音',
];
