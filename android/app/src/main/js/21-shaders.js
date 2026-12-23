// SPDX-License-Identifier: GPL-3.0-or-later
// ---- shaders
// three.js' physical material works out light for every pixel that this page never has: a light probe's nine
// coefficients (all zero without a LightProbe) and the reflections of an environment map (multiplied by zero
// without one). Compilers may not drop either, as 0 * x is not 0 for every x. That was more than half of the
// GPU's time for the 3D scene; without it the pixels are the same, bit for bit.
var lightProbes = true;   // the page may use them (editScript looks at the game's script)
(function () {
  var p = H.WebGLRenderingContext.prototype, shaderSource = p.shaderSource;
  var PROBE = 'irradiance += getLightProbeIrradiance( lightProbe, geometry );';
  var SPECULAR = 'RE_IndirectSpecular( radiance, iblIrradiance, clearcoatRadiance, geometry, material, reflectedLight );';
  p.shaderSource = function (shader, source) {
    source = String(source);
    if (!lightProbes) source = source.replace(PROBE, '');
    source = source.replace(SPECULAR, '\n#ifdef USE_ENVMAP\n' + SPECULAR + '\n#endif\n');
    return shaderSource.call(this, shader, source);
  };
})();
