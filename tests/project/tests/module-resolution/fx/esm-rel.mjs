// 相对说明符以本文件所在目录为基准（Node 的规矩）
import { seen as targetSeen } from './esm-target.mjs';

export const seen = targetSeen;
