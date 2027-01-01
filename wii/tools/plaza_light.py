"""Lighting of the plaza models as the original computes it (docs/plans/wii-native-plaza.md,
"Model shader"): gsys_default pixel shader (gsys_model_shader_cafe.szs, gsys_system.sharcfb entry 1)

    c = albedo * (amb + lerp(ground, sky, dot(n, hemi_dir) + 0.5)
                  + sat(-dot(n, dir0)) * col0 + sat(-dot(n, dir1)) * col1)

with the lights of the env set "gsys_default" (env.baglenvset: Field_DirLgt_00, Field_DirLgt_01,
HemisphereLight0, Field_Fog_00) and their values from env.baglenv.

Not yet verified in the running original: the set binds no AmbientLight, so amb is taken as 0;
the hemisphere direction is passed normalised and halved (the shader adds 0.5 to the dot product).
"""
import numpy as np

DIR0 = np.array((0.5, -0.7071, -0.5)); COL0 = np.array((1.0, 1.0, 1.0)) * 1.0           # Field_DirLgt_00
DIR1 = np.array((-0.6765, 0.291, 0.6765)); COL1 = np.array((0.5922, 0.8314, 1.0)) * 1.0  # Field_DirLgt_01
HEMI_DIR = np.array((0.04, 0.286, -0.272))                                                # HemisphereLight0
SKY = np.array((0.6392, 0.6392, 0.6392)) * 1.0
GROUND = np.array((0.3843, 0.4392, 0.4745)) * 1.0
AMB = np.zeros(3)                                   # no AmbientLight in the gsys_default set
FOG = (2160.0, 2610.0, (1.0, 1.0, 1.0))             # Field_Fog_00 (start, end, colour)


def light(n):
    """per-normal light factor (N x 3), multiplies the albedo texture"""
    n = np.asarray(n, float)
    n = n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-6)
    h = n @ (HEMI_DIR / np.linalg.norm(HEMI_DIR) * 0.5) + 0.5
    c = AMB + GROUND + np.outer(h, SKY - GROUND)
    c += np.outer(np.clip(-(n @ DIR0), 0, 1), COL0)
    c += np.outer(np.clip(-(n @ DIR1), 0, 1), COL1)
    return c
